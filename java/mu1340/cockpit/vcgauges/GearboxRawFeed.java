package cockpit.vcgauges;

import java.io.FileInputStream;
import java.io.FileNotFoundException;
import java.io.IOException;
import java.util.StringTokenizer;

final class GearboxRawFeed implements Runnable {
    private static final String[] DIRECTORIES = {"/net/rcc/dev/shmem/", "/dev/shmem/"};
    private static final String[] FILES = {"vc-can640.raw", "vc-can647.raw", "vc-can441.feed"};
    private final boolean[] failed = new boolean[GaugeModel.GAUGES];
    private final GaugeModel model;
    private long previousSequence = -1L;
    private volatile boolean running;

    GearboxRawFeed(GaugeModel model) {
        this.model = model;
    }

    void start() {
        running = true;
        Thread worker = new Thread(this, "VcTemperatureRaw");

        worker.setDaemon(true);
        worker.start();
    }

    void stop() {
        running = false;
        invalidate();
    }

    static long checksum(String text) {
        long value = 2166136261L;

        for (int index = 0; index < text.length(); index++) {
            char character = text.charAt(index);

            if (character > 127) {
                return -1L;
            }

            value = ((value ^ character) * 16777619L) & 0xffffffffL;
        }

        return value;
    }

    synchronized boolean offer(String line, long now) {
        try {
            if (line == null || line.length() > 127 || !line.endsWith("\n")) {
                throw new IllegalArgumentException();
            }

            String record = line.substring(0, line.length() - 1);
            int separator = record.lastIndexOf(' ');

            if (separator < 1 || record.length() - separator != 9) {
                throw new IllegalArgumentException();
            }

            String payload = record.substring(0, separator);
            long expected = Long.parseLong(record.substring(separator + 1), 16);

            if (checksum(payload) != expected) {
                throw new IllegalArgumentException();
            }

            StringTokenizer fields = new StringTokenizer(payload, " ");

            if (fields.countTokens() != 6
                || !"VC441".equals(fields.nextToken())
                || !"1".equals(fields.nextToken())) {
                throw new IllegalArgumentException();
            }

            long sequence = Long.parseLong(fields.nextToken());
            int available = Integer.parseInt(fields.nextToken());
            int raw = Integer.parseInt(fields.nextToken());
            long timeout = Long.parseLong(fields.nextToken());

            if (sequence < 1L
                || sequence > 0xffffffffL
                || available < 0
                || available > 1
                || raw < 0
                || raw > 255
                || timeout < 1L
                || timeout > 10000L) {
                throw new IllegalArgumentException();
            }

            if (previousSequence < 0L) {
                previousSequence = sequence;
                model.invalidateRawGearbox();

                return true;
            }

            long advance = (sequence - previousSequence) & 0xffffffffL;

            if (advance >= 0x80000000L) {
                model.invalidateRawGearbox();

                return false;
            }

            if (advance != 0L) {
                previousSequence = sequence;
                model.setRawGearbox(raw, available == 1, now, timeout);
            }
            else if (available == 0) {
                model.invalidateRawGearbox();
            }

            return true;
        } catch (RuntimeException invalid) {
            model.invalidateRawGearbox();

            return false;
        }
    }

    private String read(String path) throws IOException {
        FileInputStream input = new FileInputStream(path);

        try {
            byte[] bytes = new byte[128];
            int length = 0;
            int received;

            while (length < bytes.length
                   && (received = input.read(bytes, length, bytes.length - length)) > 0) {
                length += received;
            }

            if (length == 0 || length == bytes.length || input.read() != -1) {
                throw new IOException("incomplete or oversized RAM record");
            }

            return new String(bytes, 0, length, "US-ASCII");
        } finally {
            input.close();
        }
    }

    private void poll(int gauge) {
        String line = null;

        for (int index = 0; index < DIRECTORIES.length; index++) {
            try {
                line = read(DIRECTORIES[index] + FILES[gauge]);
                break;
            } catch (FileNotFoundException absent) {
            } catch (IOException error) {
                if (!failed[gauge]) {
                    Trace.log(FILES[gauge] + ": " + error);
                }

                failed[gauge] = true;
                break;
            }
        }

        if (!running) {
            return;
        }

        long now = System.currentTimeMillis();
        boolean accepted =
            gauge == GaugeModel.GEARBOX
            ? offer(line, now)
            : model.offerRawTemperature(gauge, line, now);

        if (line != null && !accepted && !failed[gauge]) {
            Trace.log(FILES[gauge] + ": invalid or old record");
        }

        if (accepted || line != null) {
            failed[gauge] = !accepted;
        }
    }

    private void invalidate() {
        model.invalidateRawGearbox();
        model.offerRawTemperature(GaugeModel.OIL, null, 0L);
        model.offerRawTemperature(GaugeModel.COOLANT, null, 0L);
    }

    public void run() {
        while (running) {
            for (int gauge = 0; gauge < FILES.length && running; gauge++) {
                poll(gauge);
            }

            try {
                Thread.sleep(100L);
            } catch (InterruptedException stopped) {
                running = false;
            }
        }

        invalidate();
    }

}
