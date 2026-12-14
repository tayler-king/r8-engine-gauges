package de.audi.tghu.terminalmode.hmi;

import cockpit.vcgauges.GaugeScreenFactory;
import de.audi.atip.activator.AbstractHMIActivator;
import de.audi.atip.hmi.HMIConditionBank;
import de.audi.atip.hmi.view.AbstractScreenFactory;
import de.audi.atip.model.TerminalModeModelBank;
import de.audi.tghu.terminalmode.hmi.evohighmmikombi.TerminalModeConditionBank;
import de.audi.tghu.terminalmode.hmi.evohighmmikombi.TerminalModeScreenFactory;

/**
 * The HMI application of the smartphone interface (CarPlay), as the unit's own class of this name,
 * except that its screens come from a factory that adds the gauges to the CarPlay screen. The patch
 * archive stands ahead of lsd.jxe on the boot class path, so this class replaces the unit's. Should
 * the factory with the gauges not load, the unit's own factory is used and the screens are the
 * unit's.
 */
public class Activator extends AbstractHMIActivator {
    private TerminalModeScreenFactory instance = null;
    private TerminalModeConditionBank conditionBank;

    public Activator() {
        super(
            32,
            "TerminalMode",
            System.getProperty("variant.skin", "EvoHighMMIKombi"),
            new TerminalModeModelBank());
    }

    protected synchronized AbstractScreenFactory getScreenFactory() {
        if (this.instance == null) {
            try {
                this.instance = new GaugeScreenFactory(this.getFramework());
            } catch (Throwable unavailable) {
                this.instance = new TerminalModeScreenFactory(this.getFramework());
            }
        }

        return this.instance;
    }

    public HMIConditionBank getConditionBank() {
        if (this.conditionBank == null) {
            this.conditionBank =
                new TerminalModeConditionBank((TerminalModeScreenFactory) this.getScreenFactory());
        }

        return this.conditionBank;
    }

}
