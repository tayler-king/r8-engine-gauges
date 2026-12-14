package cockpit.vcgauges;

import de.audi.atip.base.IFrameworkAccess;
import de.audi.atip.hmi.view.Screen;
import de.audi.atip.log.Level;
import de.audi.tghu.terminalmode.hmi.evohighmmikombi.TerminalModeScreenFactory;
import de.esolutions.hmi.widgets.audi.evo.ScreenWidgetEVO;

/** The screens of the smartphone interface, with the gauges added to the CarPlay screen. */
public class GaugeScreenFactory extends TerminalModeScreenFactory {
    /** The unit's screen that shows the smartphone's picture. */
    private static final int CARPLAY_SCREEN = 3200000;

    /** The picture the unit sends to the cluster is 1440 x 540 pixels. */
    private static final int PICTURE_WIDTH = 1440;

    private static final int PICTURE_HEIGHT = 540;

    private static GaugeModel model;

    public GaugeScreenFactory(IFrameworkAccess framework) {
        super(framework);
        Trace.log("factory created: the patch is loaded");
    }

    protected Screen createScreen(int screenId, int terminal) {
        Screen screen = super.createScreen(screenId, terminal);

        if (screenId == CARPLAY_SCREEN && screen instanceof ScreenWidgetEVO) {
            try {
                GaugeController gauges = new GaugeController();

                gauges.setRenderer(new GaugeRenderer(gauges, this.model()));
                gauges.setBounds(0, 0, PICTURE_WIDTH, PICTURE_HEIGHT);
                ((ScreenWidgetEVO) screen).add(gauges);
                Trace.log(
                    "screen "
                    + screenId
                    + " (terminal "
                    + terminal
                    + "): gauges widget added; trace "
                    + Trace.state());
            } catch (Throwable failure) {
                Trace.log("screen " + screenId + ": gauges widget not added: " + failure);
                getFramework()
                .getLogChannel("VcGauges")
                .log(Level.ERR, "GaugeScreenFactory: no gauges: %1", failure);
            }
        }
        else if (screenId == CARPLAY_SCREEN) {
            Trace.log("screen " + screenId + " is a " + screen + ": no gauges");
        }

        return screen;
    }

    /** The readings the gauges show, and the feed that keeps them up to date, exist once. */
    private GaugeModel model() {
        synchronized (GaugeScreenFactory.class) {
            if (model == null) {
                GaugeModel created = new GaugeModel();

                new GaugeFeed(getFramework(), created).start();
                model = created;
            }

            return model;
        }
    }

}
