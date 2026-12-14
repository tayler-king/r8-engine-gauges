package cockpit.vcgauges;

/**
 * What the car has reported: three temperatures and the tyres. The DSI callbacks write it, the
 * renderer reads it; a reading is turned into the text, the colour and the bar the gauges show in
 * {@link #view}.
 */
final class GaugeModel {
    static final int OIL = 0;
    static final int COOLANT = 1;
    static final int GEARBOX = 2;
    static final int GAUGES = 3;
    static final int WHEELS = 4;
    private static final int OFFERED = 2;
    private static final int UNKNOWN = -1;

    /** The raw pressure a wheel reports while it has none. */
    private static final int NO_PRESSURE = 32768;

    /** What the unit's own tyre page shows for a wheel that has none. */
    private static final String NONE = "---";

    private static final int GREEN = 0xff00ff00;
    private static final int YELLOW = 0xffffff00;
    private static final int RED = 0xffff0000;
    private static final int WHITE = 0xffffffff;

    /** The tyre pressure units of the DSI service. */
    private static final int BAR = 0;

    private static final int PSI = 1;
    private static final int KPA = 2;

    /**
     * The fill of the original bar follows 0.008217 per degree from 44.5 degrees (empty) to 166.2
     * degrees (full).
     */
    private static final float LEVEL_PER_DEGREE = 0.008217f;

    private static final float LEVEL_AT_ZERO = -0.36576f;
    private static final String[] UNIT_NAMES = {"bar", "psi", "kPa"};
    private static final String[] GAUGE_NAMES = {"oil", "coolant", "gearbox"};

    /**
     * Oil and coolant readings can flicker at rounding boundaries; gearbox values are always reported
     * directly.
     */
    private static final float HOLD_RANGE = 1.0f;

    private static final long HOLD_MILLISECONDS = 2000L;

    private final boolean[] valid = new boolean[GAUGES];
    private final boolean[] fahrenheit = new boolean[GAUGES];
    private final float[] reading = new float[GAUGES];

    /** The reading that waits to be shown and since when (0 for none). */
    private final float[] held = new float[GAUGES];

    private final long[] heldSince = new long[GAUGES];
    private final int[] option = {UNKNOWN, UNKNOWN, UNKNOWN};
    private final int[] pressure = new int[WHEELS];
    private final int[] temperature = new int[WHEELS];
    private final int[] state = new int[WHEELS];
    private final RawTemperatureSequence[] rawTemperatures = {
        new RawTemperatureSequence(0x640), new RawTemperatureSequence(0x647)
    };
    private final boolean[] rawSource = new boolean[GAUGES];
    private long rawGearboxMilliseconds;
    private long rawGearboxTimeout;
    private long rawGearboxSettleAt;
    private int rawGearboxPrevious = -1;
    private int rawGearboxFiltered;
    private boolean rawGearboxAvailable;
    private boolean tyresValid;
    private int tyreOption = UNKNOWN;
    private int pressureUnit = UNKNOWN;
    private int temperatureUnit = UNKNOWN;
    private int version = 1;

    /** What the gauges show, worked out from the readings. */
    static final class View {
        final boolean[] valid = new boolean[GAUGES];
        final String[] value = new String[GAUGES];
        final String[] unit = new String[GAUGES];

        /** How many of the bar's columns are filled, from the left. */
        final int[] columns = new int[GAUGES];

        final String[] pressure = new String[WHEELS];
        final String[] temperature = new String[WHEELS];
        final int[] color = new int[WHEELS];
        int version;

        /**
         * Whether the gauges look the same for both views: the version, which counts every report, is
         * left out.
         */
        boolean looksLike(View other) {
            for (int gauge = 0; gauge < GAUGES; gauge++) {
                if (valid[gauge] != other.valid[gauge]
                    || columns[gauge] != other.columns[gauge]
                    || !value[gauge].equals(other.value[gauge])
                    || !unit[gauge].equals(other.unit[gauge])) {
                    return false;
                }
            }

            for (int wheel = 0; wheel < WHEELS; wheel++) {
                if (color[wheel] != other.color[wheel]
                    || !pressure[wheel].equals(other.pressure[wheel])
                    || !temperature[wheel].equals(other.temperature[wheel])) {
                    return false;
                }
            }

            return true;
        }

    }

    synchronized int version() {
        return version;
    }

    /** A temperature from the car; the unit is Fahrenheit when the car says so, Celsius otherwise. */
    synchronized void setTemperature(int gauge, boolean valid, float value, boolean fahrenheit) {
        if (gauge != GEARBOX && rawSource[gauge]) {
            return;
        }

        updateTemperature(gauge, valid, value, fahrenheit, System.currentTimeMillis());
    }

    private void updateTemperature(
        int gauge, boolean valid, float value, boolean fahrenheit, long now) {
        boolean near =
            gauge != GEARBOX
            && valid
            && this.valid[gauge]
            && this.fahrenheit[gauge] == fahrenheit
            && value != this.reading[gauge]
            && Math.abs(value - this.reading[gauge]) <= HOLD_RANGE;

        if (near) {
            if (this.heldSince[gauge] == 0L) {
                this.heldSince[gauge] = now;
            }

            this.held[gauge] = value;

            return;
        }

        this.heldSince[gauge] = 0L;

        if (this.valid[gauge] != valid
            || this.reading[gauge] != value
            || this.fahrenheit[gauge] != fahrenheit) {
            this.valid[gauge] = valid;
            this.reading[gauge] = value;
            this.fahrenheit[gauge] = fahrenheit;
            version++;
            Trace.log(
                "temperature "
                + GAUGE_NAMES[gauge]
                + ": "
                + (valid ? value + (fahrenheit ? " F" : " C") : "not valid"));
        }
    }

    synchronized boolean offerRawTemperature(int gauge, String line, long now) {
        RawTemperatureSequence source = rawTemperatures[gauge];
        boolean accepted = source.offer(line, now);
        RawTemperatureRecord sample = source.current(now);

        if (sample == null) {
            if (rawSource[gauge]) {
                updateTemperature(gauge, false, 0f, false, now);
            }

            return accepted;
        }

        // Only advancing records take ownership. Never fall back to a different source on expiry.
        if (!rawSource[gauge]) {
            rawSource[gauge] = true;
            setOption(gauge, OFFERED);
            Trace.log("using raw CAN " + Integer.toHexString(sample.sourceIdentifier));
        }

        int raw = sample.telegram()[gauge == OIL ? 16 : 14] & 255;
        // R8 KSS ROM-default oil threshold; coolant 255 is a valid value, unlike oil and gearbox.
        boolean valid = gauge == OIL ? raw > 120 && raw <= 252 : raw >= 3;
        float degrees = gauge == OIL ? raw - 60 : raw * 0.75f - 48f;

        updateTemperature(gauge, valid, valid ? degrees : 0f, false, now);

        return accepted;
    }

    /** Shows the readings that stayed within a degree of the shown one for long enough. */
    synchronized void settle(long now) {
        for (int gauge = 0; gauge < rawTemperatures.length; gauge++) {
            if (rawSource[gauge] && rawTemperatures[gauge].current(now) == null) {
                updateTemperature(gauge, false, 0f, false, now);
            }
        }

        if (rawSource[GEARBOX]
            && valid[GEARBOX]
            && (now < rawGearboxMilliseconds ||
                now - rawGearboxMilliseconds >= rawGearboxTimeout)) {
            setTemperature(GEARBOX, false, 0f, false);
        }

        if (rawSource[GEARBOX] && rawGearboxSettleAt != 0L && now >= rawGearboxSettleAt) {
            int celsius = rawGearboxPrevious - 58;

            rawGearboxSettleAt = 0L;

            if (celsius != rawGearboxFiltered) {
                rawGearboxFiltered += celsius > rawGearboxFiltered ? 1 : -1;

                if (rawGearboxFiltered != celsius) {
                    rawGearboxSettleAt = now + 10000L;
                }
            }

            setTemperature(
                GEARBOX,
                rawGearboxAvailable
                && now >= rawGearboxMilliseconds
                && now - rawGearboxMilliseconds < rawGearboxTimeout
                && rawGearboxFiltered > 44,
                rawGearboxFiltered > 196 ? 196 : rawGearboxFiltered,
                false);
        }

        for (int gauge = 0; gauge < GAUGES; gauge++) {
            if (heldSince[gauge] != 0L && now - heldSince[gauge] >= HOLD_MILLISECONDS) {
                heldSince[gauge] = 0L;
                reading[gauge] = held[gauge];
                version++;
                Trace.log(
                    "temperature "
                    + GAUGE_NAMES[gauge]
                    + ": "
                    + reading[gauge]
                    + (fahrenheit[gauge] ? " F" : " C"));
            }
        }
    }

    synchronized void setRawGearbox(int raw, boolean available, long now, long timeout) {
        int celsius = raw - 58;

        if (rawGearboxPrevious >= 0
            && rawGearboxPrevious <= 254
            && raw >= 0
            && raw <= 254
            && Math.abs(celsius - rawGearboxFiltered) <= 1) {
            if (raw != rawGearboxPrevious && celsius != rawGearboxFiltered) {
                rawGearboxSettleAt = now + 10000L;
            }

            celsius = rawGearboxFiltered;
        }

        rawGearboxPrevious = raw;
        rawGearboxFiltered = celsius;
        rawGearboxMilliseconds = now;
        rawGearboxTimeout = timeout;
        rawGearboxAvailable = available && raw >= 0 && raw < 255 && timeout > 0;
        rawSource[GEARBOX] = true;
        setOption(GEARBOX, OFFERED);
        setTemperature(
            GEARBOX, rawGearboxAvailable && celsius > 44, celsius > 196 ? 196 : celsius, false);
    }

    synchronized void invalidateRawGearbox() {
        rawGearboxAvailable = false;

        if (rawSource[GEARBOX]) {
            setTemperature(GEARBOX, false, 0f, false);
        }
    }

    synchronized void rejectGearboxDsi() {
        if (!rawSource[GEARBOX]) {
            setTemperature(GEARBOX, false, 0f, false);
        }
    }

    /**
     * Whether the car has the sensor (the state of the DSI view option; unknown until it arrives).
     */
    synchronized void setOption(int gauge, int state) {
        if (rawSource[gauge]) {
            state = OFFERED;
        }

        if (option[gauge] != state) {
            option[gauge] = state;
            version++;
            Trace.log("view option " + GAUGE_NAMES[gauge] + ": " + state);
        }
    }

    synchronized void setTyreOption(int state) {
        if (tyreOption != state) {
            tyreOption = state;
            version++;
            Trace.log("view option tyres: " + state);
        }
    }

    /**
     * The tyre display of the car: pressures and temperatures per wheel (front left, front right,
     * rear left, rear right).
     */
    synchronized void setTyres(
        boolean valid,
        int pressureUnit,
        int[] pressure,
        int temperatureUnit,
        int[] temperature,
        int[] state) {
        boolean same =
            tyresValid == valid
            && this.pressureUnit == pressureUnit
            && this.temperatureUnit == temperatureUnit;

        for (int wheel = 0; wheel < WHEELS; wheel++) {
            same &=
                this.pressure[wheel] == pressure[wheel]
                && this.temperature[wheel] == temperature[wheel]
                && this.state[wheel] == state[wheel];
        }

        if (same) {
            return;
        }

        tyresValid = valid;
        this.pressureUnit = pressureUnit;
        this.temperatureUnit = temperatureUnit;
        System.arraycopy(pressure, 0, this.pressure, 0, WHEELS);
        System.arraycopy(temperature, 0, this.temperature, 0, WHEELS);
        System.arraycopy(state, 0, this.state, 0, WHEELS);
        version++;
        Trace.log(
            "tyres "
            + (valid ? "valid" : "not valid")
            + ": pressure "
            + list(pressure)
            + " unit "
            + pressureUnit
            + ", temperature "
            + list(temperature)
            + " unit "
            + temperatureUnit
            + ", state "
            + list(state));
    }

    private static String list(int[] values) {
        StringBuffer text = new StringBuffer("[");

        for (int index = 0; index < values.length; index++) {
            text.append(index == 0 ? "" : " ").append(values[index]);
        }

        return text.append("]").toString();
    }

    /** Works out what the gauges show now. */
    synchronized void view(View view) {
        view.version = version;

        for (int gauge = 0; gauge < GAUGES; gauge++) {
            boolean usable = valid[gauge] && (option[gauge] == UNKNOWN || option[gauge] == OFFERED);

            view.valid[gauge] = usable;
            view.value[gauge] = usable ? Integer.toString(round(reading[gauge])) : NONE;
            view.unit[gauge] = fahrenheit[gauge] ? "\u00b0F" : "\u00b0C";
            view.columns[gauge] = usable ? columns(celsius(reading[gauge], fahrenheit[gauge])) : 0;
        }

        // Comfort can withdraw the view option without sending another wheel snapshot.
        boolean available = tyresValid && (tyreOption == UNKNOWN || tyreOption == OFFERED);

        for (int wheel = 0; wheel < WHEELS; wheel++) {
            view.pressure[wheel] = available ? pressureText(pressure[wheel], pressureUnit) : NONE;
            boolean none =
                NONE.equals(view.pressure[wheel])
                || temperature[wheel] == NO_PRESSURE
                || (temperatureUnit != 0 && temperatureUnit != 1);

            view.temperature[wheel] =
                none ? NONE : temperature[wheel] + (temperatureUnit == 1 ? " \u00b0F" : " \u00b0C");
            view.color[wheel] = none ? WHITE : color(state[wheel]);
        }
    }

    private static int round(float value) {
        return (int) (value < 0 ? value - 0.5f : value + 0.5f);
    }

    private static float celsius(float value, boolean fahrenheit) {
        return fahrenheit ? (value - 32f) * 5f / 9f : value;
    }

    /**
     * The number of columns of the bar that are filled for a temperature, as the original bar fills
     * them.
     */
    static int columns(float celsius) {
        float level = celsius * LEVEL_PER_DEGREE + LEVEL_AT_ZERO;
        int columns;

        level = level < 0f ? 0f : level > 1f ? 1f : level;
        columns = (int) Math.floor(215f * level - 0.5f);

        return columns < 0 ? 0 : columns > BarSprites.WIDTH ? BarSprites.WIDTH : columns;
    }

    /**
     * The text of a pressure: the car reports it in steps of a tenth of a bar, half a psi or ten kPa,
     * whatever it is measured in, and the page of the cluster shows it with one decimal for bar and
     * psi.
     */
    static String pressureText(int raw, int unit) {
        if (raw < 0 || raw == NO_PRESSURE || unit < BAR || unit > KPA) {
            return NONE;
        }

        switch (unit) {
        case BAR:
            return raw / 10 + "." + raw % 10 + " " + UNIT_NAMES[unit];

        case PSI:
            return raw / 2 + (raw % 2 == 0 ? ".0" : ".5") + " " + UNIT_NAMES[unit];

        default:
            return raw * 10 + " " + UNIT_NAMES[unit];
        }
    }

    /**
     * The colour a wheel's pressure gets, as the tyre page of the cluster gives it (found by feeding
     * that page every state): yellow for a low pressure warning, red for a hard warning or a
     * breakdown, white while the wheel is not displayed or unknown, green for every other state.
     */
    static int color(int state) {
        switch (state) {
        case 1:
        case 5:
            return WHITE;

        case 2:
            return YELLOW;

        case 3:
        case 4:
            return RED;

        default:
            return GREEN;
        }
    }

}
