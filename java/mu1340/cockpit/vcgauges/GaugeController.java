package cockpit.vcgauges;

import de.esolutions.hmi.widgets.audi.base.widgets.AbstractWidgetController;
import de.esolutions.hmi.widgets.audi.base.widgets.IRenderer;

/** The widget that holds the gauges; the renderer draws them. */
public final class GaugeController extends AbstractWidgetController {
    private IRenderer renderer;

    public IRenderer getRenderer() {
        return this.renderer;
    }

    public void setRenderer(IRenderer renderer) {
        this.renderer = renderer;
    }

}
