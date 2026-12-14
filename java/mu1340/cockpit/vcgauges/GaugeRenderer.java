package cockpit.vcgauges;

import de.audi.atip.hmi.event.TimerSyncer;
import de.audi.atip.log.Level;
import de.audi.atip.mmicombi.IViewSizeManager;
import de.audi.atip.timer.Timer;
import de.audi.atip.timer.TimerListener;
import de.audi.tghu.hmi.evo.HMITerminalEvo;
import de.esolutions.hmi.widgets.audi.base.AbstractRenderer;
import de.esolutions.hmi.widgets.audi.base.FontLoader;
import de.esolutions.hmi.widgets.audi.base.HMIImage;
import de.esolutions.hmi.widgets.audi.base.InitializationContext;
import de.esolutions.hmi.widgets.audi.base.RedrawContext;
import de.esolutions.hmi.widgets.audi.base.eal.EALManager;
import de.esolutions.hmi.widgets.audi.base.eal.IWrappedFont;
import de.esolutions.hmi.widgets.audi.base.eal.IWrappedNode3D;
import de.esolutions.hmi.widgets.audi.base.eal.IWrappedNode3DImage;
import de.esolutions.hmi.widgets.audi.base.eal.IWrappedNode3DText;
import de.esolutions.hmi.widgets.audi.base.eal.IWrappedTexture;
import de.esolutions.hmi.widgets.audi.base.eal.TextureDescription;
import de.esolutions.hmi.widgets.audi.base.widgets.AbstractWidgetController;
import de.esolutions.hmi.widgets.audi.evo.high.RedrawContextHigh;
import de.esolutions.hmi.widgets.audi.evo.high.widgets.AbstractRendererHigh;
import java.nio.ByteBuffer;
import org.osgi.framework.BundleContext;
import org.osgi.framework.ServiceReference;

/**
 * Draws the gauges beside the smartphone's picture: the oil, coolant and gearbox oil temperature as
 * a bar with a title, a value and the unit in a column on the left, the tyre pressures and
 * temperatures in a block on the right. It is the layout of the carplay-gauges-tpms patch of the
 * cluster firmware, in the pixels of the picture the unit sends to the cluster; the nodes it makes
 * are the unit's own, so the unit draws them as it draws its screens.
 */
public final class GaugeRenderer extends AbstractRendererHigh implements TimerListener {
    private static final int SMALL_STAGE = 1;
    private static final long TICK_MILLISECONDS = 250L;

    /**
     * The frames a new picture needs: the unit loads a texture while it draws it first, and draws no
     * more until it changes.
     */
    private static final int REFRESHES = 8;

    private static final int WHITE = 0xffffffff;
    private static final int TEXT_SIZE = 18;
    private static final int TYRE_SIZE = 19;

    /**
     * The engine's text sits one pixel lower than the cluster's, which the layout below is measured
     * on.
     */
    private static final int TEXT_DROP = -1;

    /**
     * Cache keys of the bar pictures, far from the unit's own image numbers: one range for each bar.
     */
    private static final int KEY_BASE = 0x56470000;

    private static final int KEY_STRIDE = 0x100;

    /**
     * The column of the temperature gauges: where a bar starts and the pixels from its start to its
     * text.
     */
    private static final int GAUGE_X = 123;

    private static final int[] GAUGE_Y = {141, 189, 237};
    private static final String[] GAUGE_TITLES = {"ENGINE OIL", "COOLANT", "GEARBOX"};
    private static final int TEXT_RISE = 5;
    private static final int TITLE_BACK = 1;
    private static final int DEGREE_AHEAD = 193;
    private static final int VALUE_GAP = 2;
    private static final int DASH_SHIFT = 1;

    /** The block of the tyres, centred on the right dial. */
    private static final int CENTRE = 1209;

    private static final int HALF_GAP = 14;
    private static final int TITLE_LINE = 136;
    private static final int FRONT = 166;
    private static final int PITCH = 57;
    private static final int LINE = 24;
    private static final String TYRE_TITLE = "TYRE PRESSURES";

    private static final byte[] EMPTY_BAR = BarSprites.empty();
    private static final byte[] FULL_BAR = BarSprites.full();

    private final GaugeController controller;
    private final GaugeModel model;

    /** What the last picture showed, and what the car reports now. */
    private final GaugeModel.View view = new GaugeModel.View();

    private final GaugeModel.View next = new GaugeModel.View();
    private final Label[] titles = new Label[GaugeModel.GAUGES];
    private final Label[] values = new Label[GaugeModel.GAUGES];
    private final Label[] units = new Label[GaugeModel.GAUGES];
    private final IWrappedNode3DImage[] bars = new IWrappedNode3DImage[GaugeModel.GAUGES];
    private final int[] columns = {-1, -1, -1};
    private final Label[] pressures = new Label[GaugeModel.WHEELS];
    private final Label[] temperatures = new Label[GaugeModel.WHEELS];
    private Label tyreTitle;
    private IWrappedNode3D root;
    private Timer timer;
    private Object viewSizes;
    private boolean allowedBefore;
    private boolean onScreenBefore;

    /** Whether the first state of the screen has been traced. */
    private boolean stateTraced;

    private boolean drawTraced;

    /**
     * Set when drawing failed: the screen is left as the unit makes it, because a screen that fails
     * to paint stays blank.
     */
    private boolean failed;

    private int drawn;
    private int refreshes;

    public GaugeRenderer(GaugeController controller, GaugeModel model) {
        this.controller = controller;
        this.model = model;
    }

    public AbstractWidgetController getAbstractController() {
        return this.controller;
    }

    public void connect(InitializationContext context) {
        super.connect(context);
        this.startTimer();
    }

    public void render(RedrawContext context) {
        if (!this.dirty || this.failed) {
            return;
        }

        try {
            this.draw((RedrawContextHigh) context);
        } catch (Throwable failure) {
            this.fail(failure);
        }
    }

    private void draw(RedrawContextHigh context) {
        EALManager eal = this.getEALManager();

        if (eal == null) {
            return;
        }

        this.startTimer();

        if (!this.onScreen() || !this.allowed()) {
            if (this.root != null) {
                this.root.setVisible(false);
            }

            return;
        }

        if (this.root == null) {
            this.create(context, eal);
        }

        this.model.view(this.view);
        this.drawn = this.view.version;
        this.drawGauges(eal);
        this.drawTyres();
        this.root.setPosition(0.0F, 0.0F, 0.0F);
        this.root.setVisible(true);

        if (!this.drawTraced) {
            this.drawTraced = true;
            Trace.log("first draw: the gauges are in the picture; " + describe(this.view));
        }
    }

    private void fail(Throwable failure) {
        this.failed = true;
        Trace.log("gauges disabled: " + failure);
        logChannel.log(Level.ERR, "VcGauges: gauges disabled: %1", failure);
        this.stopTimer();
        try {
            if (this.root != null) {
                this.root.setVisible(false);
            }
        } catch (Throwable ignored) {
            // the picture is as the unit makes it; nothing more can be done
        }
    }

    private boolean onScreen() {
        return this.controller.isVisible() && this.controller.isOnScreen();
    }

    /**
     * The R8's HMI runs the sport skin all the time, so only the view size decides: the large view
     * leaves the room.
     */
    private boolean allowed() {
        return this.viewSize() != SMALL_STAGE;
    }

    private int viewSize() {
        try {
            if (this.viewSizes == null) {
                BundleContext context = this.getTerminal().getFramework().getBundleCxt();
                ServiceReference reference =
                    context.getServiceReference(IViewSizeManager.class.getName());

                if (reference != null) {
                    this.viewSizes = context.getService(reference);
                }
            }

            if (this.viewSizes instanceof IViewSizeManager) {
                return ((IViewSizeManager) this.viewSizes).getCurrentViewSize();
            }
        } catch (RuntimeException unavailable) {
            this.viewSizes = null;
        }

        return 0;
    }

    private synchronized void startTimer() {
        if (this.timer == null && !this.failed) {
            try {
                this.timer = new Timer("VcGaugesTick", TICK_MILLISECONDS, false,
                                       new TimerSyncer(this));
                this.timer.start();
            } catch (RuntimeException failure) {
                this.timer = null;
                logChannel.log(Level.ERR, "VcGauges: no tick: %1", failure);
            }
        }
    }

    private void stopTimer() {
        Timer running;

        synchronized (this) {
            running = this.timer;
            this.timer = null;
        }

        if (running != null) {
            running.cancel();
        }
    }

    /**
     * Runs on the unit's event thread: paints the screen again when what the gauges show has changed.
     * The unit paints a screen when something tells it to, not when a renderer is dirty, and it needs
     * a few paints to show a new picture.
     */
    public void fireTimer(Timer expired) {
        if (this.failed) {
            return;
        }

        try {
            boolean allowed = this.allowed();
            boolean onScreen = this.onScreen();
            boolean changed;

            this.model.settle(System.currentTimeMillis());
            changed = allowed != this.allowedBefore || allowed && this.differs();

            if (!this.stateTraced || allowed != this.allowedBefore ||
                onScreen != this.onScreenBefore) {
                Trace.log(
                    "screen "
                    + (onScreen ? "on" : "off")
                    + ", gauges "
                    + (allowed ? "allowed" : "not allowed")
                    + " ("
                    + this.conditions()
                    + ")");
                this.stateTraced = true;
                this.onScreenBefore = onScreen;
            }

            this.allowedBefore = allowed;

            if (onScreen && (changed || this.refreshes > 0)) {
                if (this.refreshes > 0) {
                    this.refreshes--;
                }

                this.controller.setCompositesDirty(true);
                this.controller.triggerRepaint();
            }
        } catch (Throwable failure) {
            this.fail(failure);
        }
    }

    /**
     * Whether the car has reported something that makes the gauges look different from the picture on
     * the screen.
     */
    private boolean differs() {
        int version = this.model.version();

        if (version == this.drawn) {
            return false;
        }

        this.model.view(this.next);

        if (this.next.looksLike(this.view)) {
            this.drawn = this.next.version;

            return false;
        }

        Trace.log("shows " + describe(this.next));

        return true;
    }

    /** What decides whether the gauges are allowed, for the trace. */
    private String conditions() {
        Object terminal = this.getTerminal();
        String skin =
            terminal instanceof HMITerminalEvo
            ? Integer.toString(((HMITerminalEvo) terminal).getSkin())
            : "unknown";

        return "skin " + skin + ", view size " + this.viewSize();
    }

    private static String describe(GaugeModel.View view) {
        StringBuffer text = new StringBuffer();

        for (int gauge = 0; gauge < GaugeModel.GAUGES; gauge++) {
            text.append(GAUGE_TITLES[gauge])
            .append(" ")
            .append(view.value[gauge])
            .append(view.unit[gauge])
            .append(" (")
            .append(view.columns[gauge])
            .append(" columns); ");
        }

        text.append("tyres");

        for (int wheel = 0; wheel < GaugeModel.WHEELS; wheel++) {
            text.append(" ").append(view.pressure[wheel]);
        }

        return text.toString();
    }

    public void cancelTimer(Timer cancelled) {
    }

    private void create(RedrawContextHigh context, EALManager eal) {
        int index = context.getCalculatedNodeIndex(this.controller.getDepth());
        IWrappedFont text =
            (IWrappedFont)
            this.getTerminal()
            .getFontLoader()
            .getFont(FontLoader.STANDARD_FONT_PLAIN, 0, TEXT_SIZE);
        IWrappedFont tyres =
            (IWrappedFont)
            this.getTerminal()
            .getFontLoader()
            .getFont(FontLoader.STANDARD_FONT_PLAIN, 0, TYRE_SIZE);

        this.root =
            eal.createNode3D(
                context.parentNode,
                EALManager.createNodeName("vcGauges", this),
                this.controller.getWidth(),
                this.controller.getHeight(),
                index);

        for (int gauge = 0; gauge < GaugeModel.GAUGES; gauge++) {
            int y = GAUGE_Y[gauge] - TEXT_RISE + TEXT_DROP;

            this.bars[gauge] =
                eal.createImage3D(
                    this.root,
                    EALManager.createNodeName("bar" + gauge, this),
                    this.barPicture(eal, gauge, 0),
                    0,
                    true,
                    this);
            this.bars[gauge].setPosition((float) GAUGE_X, (float) GAUGE_Y[gauge], 0.0F);
            this.bars[gauge].setVisible(true);
            this.columns[gauge] = 0;
            this.titles[gauge] =
                new Label(eal, this.root, "title" + gauge, GAUGE_TITLES[gauge], text, this);
            this.titles[gauge].at(GAUGE_X - TITLE_BACK, y);
            this.values[gauge] = new Label(eal, this.root, "value" + gauge, "---", text, this);
            this.units[gauge] = new Label(eal, this.root, "unit" + gauge, "\u00b0C", text, this);
            this.units[gauge].at(GAUGE_X + DEGREE_AHEAD, y);
        }

        for (int wheel = 0; wheel < GaugeModel.WHEELS; wheel++) {
            this.pressures[wheel] = new Label(eal, this.root, "pressure" + wheel, "--", tyres,
                                              this);
            this.temperatures[wheel] =
                new Label(eal, this.root, "temperature" + wheel, "-- \u00b0C", tyres, this);
        }

        this.tyreTitle = new Label(eal, this.root, "tyreTitle", TYRE_TITLE, text, this);
        this.refreshes = REFRESHES;
        Trace.log("nodes created in " + this.root.getNodeName());
        logChannel.log(Level.INFO, "VcGauges: gauges created in node %1", this.root.getNodeName());
    }

    private void drawGauges(EALManager eal) {
        for (int gauge = 0; gauge < GaugeModel.GAUGES; gauge++) {
            int end = GAUGE_X + DEGREE_AHEAD;

            this.titles[gauge].text(GAUGE_TITLES[gauge], WHITE);
            this.values[gauge].text(this.view.value[gauge], WHITE);
            this.values[gauge].at(
                end - VALUE_GAP - this.values[gauge].width() +
                (this.view.valid[gauge] ? 0 : DASH_SHIFT),
                GAUGE_Y[gauge] - TEXT_RISE + TEXT_DROP);
            this.units[gauge].text(this.view.unit[gauge], WHITE);

            if (this.columns[gauge] != this.view.columns[gauge]) {
                this.columns[gauge] = this.view.columns[gauge];
                this.showPicture(eal, gauge, this.columns[gauge]);
                this.refreshes = REFRESHES;
            }

            this.bars[gauge].invalidateObject();
        }
    }

    private void drawTyres() {
        int widest = 0;

        this.tyreTitle.text(TYRE_TITLE, WHITE);
        this.tyreTitle.at(CENTRE - this.tyreTitle.width() / 2, TITLE_LINE + TEXT_DROP);

        for (int wheel = 0; wheel < GaugeModel.WHEELS; wheel++) {
            this.pressures[wheel].text(this.view.pressure[wheel], this.view.color[wheel]);
            this.temperatures[wheel].text(this.view.temperature[wheel], WHITE);
            widest = Math.max(widest, this.pressures[wheel].width());
        }

        for (int wheel = 0; wheel < GaugeModel.WHEELS; wheel++) {
            boolean left = (wheel & 1) == 0;
            int edge = CENTRE + (left ? -1 : 1) * (HALF_GAP + widest);
            int row = FRONT + (wheel >> 1) * PITCH + TEXT_DROP;

            this.pressures[wheel].at(left ? edge : edge - this.pressures[wheel].width(), row);
            this.temperatures[wheel].at(
                left ? edge : edge - this.temperatures[wheel].width(), row + LINE);
        }
    }

    /**
     * The picture of a bar with the first columns filled: the full bar to the left of them, the empty
     * bar after.
     */
    private TextureDescription barPicture(EALManager eal, int gauge, int filled) {
        ByteBuffer pixels = ByteBuffer.allocateDirect(BarSprites.WIDTH * BarSprites.HEIGHT * 4);

        for (int row = 0; row < BarSprites.HEIGHT; row++) {
            for (int column = 0; column < BarSprites.WIDTH; column++) {
                byte grey = (column <
                             filled ? FULL_BAR : EMPTY_BAR)[row * BarSprites.WIDTH + column];

                pixels.put(grey);
                pixels.put(grey);
                pixels.put(grey);
                pixels.put((byte) 255);
            }
        }

        pixels.rewind();

        return eal.createTextureDescription(
            pixels,
            HMIImage.PIXEL_FORMAT_RGBA8888,
            BarSprites.WIDTH,
            BarSprites.HEIGHT,
            eal.getIconLabelCache(),
            new Integer(KEY_BASE + gauge * KEY_STRIDE + filled));
    }

    private void showPicture(EALManager eal, int gauge, int filled) {
        IWrappedTexture texture = this.barPicture(eal, gauge, filled).getTexture(this);

        if (texture == null) {
            Trace.log("no texture for " + filled + " columns of the bar " + gauge);
            logChannel.log(Level.ERR, "VcGauges: no texture for %1 columns", new Integer(filled));

            return;
        }

        this.bars[gauge].setTexture(texture, true, this);
        texture.releaseTexture(false, this);
    }

    public void disconnect() {
        EALManager eal = this.getEALManager();

        this.stopTimer();
        try {
            if (eal != null && this.root != null) {
                for (int gauge = 0; gauge < GaugeModel.GAUGES; gauge++) {
                    if (this.bars[gauge] != null) {
                        eal.destroy(this.bars[gauge]);
                        this.bars[gauge] = null;
                    }
                }

                eal.destroy(this.root);
            }
        } catch (Throwable failure) {
            logChannel.log(Level.ERR, "VcGauges: gauges not removed: %1", failure);
        }

        this.root = null;
        this.viewSizes = null;
        super.disconnect();
    }

    /** A text node that is changed only when its text, colour or place is. */
    private static final class Label {
        private final IWrappedNode3DText node;
        private final IWrappedFont font;
        private String text;
        private int color;
        private boolean coloured;
        private int x = Integer.MIN_VALUE;
        private int y = Integer.MIN_VALUE;

        Label(
            EALManager eal,
            IWrappedNode3D parent,
            String name,
            String text,
            IWrappedFont font,
            AbstractRenderer owner) {
            this.text = text;
            this.font = font;
            this.node = eal.createText3D(parent, EALManager.createNodeName(name, owner), text,
                                         font);
            this.node.setVisible(true);
        }

        void text(String text, int color) {
            if (!text.equals(this.text)) {
                this.node.setText(text, this.font);
                this.text = text;
                this.coloured = false;
            }

            if (!this.coloured || color != this.color) {
                this.node.getInterfaceText().setColor(EALManager.createColorCode(color));
                this.color = color;
                this.coloured = true;
            }
        }

        int width() {
            return (int) this.node.getWidth();
        }

        void at(int x, int y) {
            if (x != this.x || y != this.y) {
                this.node.setPosition((float) x, (float) y, 0.0F);
                this.x = x;
                this.y = y;
            }
        }

    }
}
