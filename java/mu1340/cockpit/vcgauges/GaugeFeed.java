package cockpit.vcgauges;

import de.audi.atip.base.IFrameworkAccess;
import de.audi.atip.log.Level;
import de.audi.atip.log.LogChannel;
import java.lang.reflect.Field;
import java.lang.reflect.InvocationHandler;
import java.lang.reflect.Method;
import java.lang.reflect.Proxy;
import java.util.Hashtable;
import org.dsi.ifc.base.DSIBase;
import org.dsi.ifc.base.DSIListener;
import org.dsi.ifc.carcomfort.DSICarComfort;
import org.dsi.ifc.carcomfort.RDKTireDisplayData;
import org.dsi.ifc.carcomfort.RDKViewOptions;
import org.dsi.ifc.carkombi.BCViewOptions;
import org.dsi.ifc.carkombi.DSICarKombi;
import org.dsi.ifc.carvehiclestates.DSICarVehicleStates;
import org.dsi.ifc.carvehiclestates.DynamicVehicleInfoMidFrequentViewOptions;
import org.dsi.ifc.global.CarBCTemperature;
import org.dsi.ifc.global.CarViewOption;
import org.osgi.framework.BundleContext;
import org.osgi.framework.ServiceReference;
import org.osgi.framework.ServiceRegistration;
import org.osgi.util.tracker.ServiceTracker;
import org.osgi.util.tracker.ServiceTrackerCustomizer;

/**
 * Subscribes to the car's DSI services and polls the optional RCC temperature records. Live raw
 * sources take precedence over DSI; the unrelated gearbox DSI value is never used.
 */
final class GaugeFeed {
    /** The state of a DSI view option that says the feature is there and can be used. */
    private static final int OFFERED = 2;

    private final LogChannel log;
    private final Subscription[] subscriptions;
    private final GearboxRawFeed rawTemperatures;
    private BundleContext context;

    GaugeFeed(IFrameworkAccess framework, GaugeModel model) {
        this.log = framework.getLogChannel("VcGauges");
        this.context = framework.getBundleCxt();
        this.rawTemperatures = new GearboxRawFeed(model);
        this.subscriptions =
            new Subscription[] {
            new Subscription(
                framework,
                model,
                DSICarKombi.class.getName(),
                "org.dsi.ifc.carkombi.DSICarKombiListener",
                new int[] {
                DSICarKombi.ATTR_BCVIEWOPTIONS,
                DSICarKombi.ATTR_BCCOOLANTTEMPERATURE,
                DSICarKombi.ATTR_BCOILTEMPERATUREVALUE
            },
                Subscription.KOMBI),
            new Subscription(
                framework,
                model,
                DSICarVehicleStates.class.getName(),
                "org.dsi.ifc.carvehiclestates.DSICarVehicleStatesListener",
                new int[] {
                DSICarVehicleStates.ATTR_DYNAMICVEHICLEINFOMIDFREQUENTVIEWOPTIONS,
                DSICarVehicleStates.ATTR_DYNAMICVEHICLEINFOMIDFREQUENT
            },
                Subscription.VEHICLE_STATES),
            new Subscription(
                framework,
                model,
                DSICarComfort.class.getName(),
                "org.dsi.ifc.carcomfort.DSICarComfortListener",
                new int[] {DSICarComfort.ATTR_RDKVIEWOPTIONS, DSICarComfort.ATTR_RDKTIREDISPLAY},
                Subscription.COMFORT),
        };
    }

    void start() {
        rawTemperatures.start();

        for (int index = 0; index < subscriptions.length; index++) {
            try {
                Trace.log("subscribe to " + subscriptions[index].service);
                subscriptions[index].start(context);
            } catch (Throwable failure) {
                Trace.log("no subscription to " + subscriptions[index].service + ": " + failure);
                log.log(
                    Level.ERR, "GaugeFeed: no subscription %1: %2", subscriptions[index].service,
                    failure);
            }
        }
    }

    void stop() {
        rawTemperatures.stop();

        for (int index = 0; index < subscriptions.length; index++) {
            subscriptions[index].stop();
        }
    }

    /**
     * One DSI service: the listener that stands in for the unit's applications, and the tracker that
     * finds the service.
     */
    private static final class Subscription implements InvocationHandler, ServiceTrackerCustomizer {
        static final int KOMBI = 1;
        static final int VEHICLE_STATES = 2;
        static final int COMFORT = 3;

        final String service;
        private final IFrameworkAccess framework;
        private final GaugeModel model;
        private final String listenerName;
        private final int[] attributes;
        private final int kind;
        private final LogChannel log;

        /** The callbacks that were traced already, with the validity they came with. */
        private final Hashtable traced = new Hashtable();

        private BundleContext context;
        private DSIListener listener;
        private ServiceRegistration registration;
        private ServiceTracker tracker;
        private Object bound;

        /** The view options of the service that were traced last. */
        private String optionsText;

        Subscription(
            IFrameworkAccess framework,
            GaugeModel model,
            String service,
            String listenerName,
            int[] attributes,
            int kind) {
            this.framework = framework;
            this.model = model;
            this.service = service;
            this.listenerName = listenerName;
            this.attributes = attributes;
            this.kind = kind;
            this.log = framework.getLogChannel("VcGauges");
        }

        void start(BundleContext context) throws ClassNotFoundException {
            Class listenerType = Class.forName(listenerName);
            Hashtable properties = new Hashtable();

            this.context = context;
            this.listener =
                (DSIListener)
                Proxy.newProxyInstance(
                    listenerType.getClassLoader(), new Class[] {listenerType}, this);
            properties.put(DSIBase.DEVICE_NAME, listenerName);
            properties.put(DSIBase.DEVICE_INSTANCE, new Integer(0));
            this.registration =
                context.registerService(DSIListener.class.getName(), listener, properties);
            this.tracker = new ServiceTracker(context, service, this);
            this.tracker.open();
            this.framework.startDSIService(service, 0);
        }

        void stop() {
            if (tracker != null) {
                tracker.close();
                tracker = null;
            }

            if (registration != null) {
                registration.unregister();
                registration = null;
            }
        }

        /** The unit's applications use the service that was registered last; so does this one. */
        public synchronized Object addingService(ServiceReference reference) {
            Object found = context.getService(reference);

            if (found instanceof DSIBase) {
                if (bound != null && bound != found) {
                    ((DSIBase) bound).clearNotification(listener);
                }

                bound = found;
                ((DSIBase) found).setNotification(attributes, listener);
                Trace.log("bound " + service + " to " + found.getClass().getName());
            }
            else {
                Trace.log(service + " is no DSI service: " + found);
            }

            return found;
        }

        public void modifiedService(ServiceReference reference, Object found) {
        }

        public synchronized void removedService(ServiceReference reference, Object found) {
            if (bound == found) {
                bound = null;

                if (kind == COMFORT) {
                    tyres(null, false);
                }
                else if (kind == KOMBI) {
                    temperature(GaugeModel.OIL, null, false);
                    temperature(GaugeModel.COOLANT, null, false);
                }
            }

            context.ungetService(reference);
        }

        public Object invoke(Object proxy, Method method, Object[] arguments) {
            String name = method.getName();

            if (method.getDeclaringClass() == Object.class) {
                if ("equals".equals(name)) {
                    return proxy == arguments[0] ? Boolean.TRUE : Boolean.FALSE;
                }

                if ("hashCode".equals(name)) {
                    return new Integer(System.identityHashCode(proxy));
                }

                return "VcGaugesListener[" + service + "]";
            }

            try {
                if (arguments != null && arguments.length == 2 && arguments[1] instanceof Integer) {
                    boolean valid = ((Integer) arguments[1]).intValue() ==
                                    DSIListener.ATTRVALIDFLAG_VALID;

                    if (traced.put(name + valid, name) == null) {
                        Trace.log("first " + name + " with valid=" + valid);
                    }

                    update(name, arguments[0], valid);
                }
            } catch (Throwable failure) {
                Trace.log(name + " failed: " + failure);
                log.log(Level.ERR, "GaugeFeed: %1 failed: %2", name, failure);
            }

            return null;
        }

        private void update(String name, Object data, boolean valid) {
            switch (kind) {
            case KOMBI:

                if ("updateBCOilTemperatureValue".equals(name)) {
                    temperature(GaugeModel.OIL, data, valid);
                }
                else if ("updateBCCoolantTemperature".equals(name)) {
                    temperature(GaugeModel.COOLANT, data, valid);
                }
                else if ("updateBCViewOptions".equals(name)) {
                    if (!valid || data == null) {
                        model.setOption(GaugeModel.OIL, 0);
                        model.setOption(GaugeModel.COOLANT, 0);
                        break;
                    }

                    BCViewOptions options = (BCViewOptions) data;
                    String text =
                        "BC view options (state/reason): oilTemperature "
                        + describe(options.oilTemperature)
                        + ", oilTemperatureValue "
                        + describe(options.oilTemperatureValue)
                        + ", coolantTemperature "
                        + describe(options.coolantTemperature)
                        + "; offered: "
                        + offered(options);

                    if (!text.equals(optionsText)) {
                        optionsText = text;
                        Trace.log(text);
                    }

                    model.setOption(GaugeModel.OIL, state(options.oilTemperatureValue));
                    model.setOption(GaugeModel.COOLANT, state(options.coolantTemperature));
                }

                break;
            case VEHICLE_STATES:

                if ("updateDynamicVehicleInfoMidFrequent".equals(name)) {
                    if (traced.put("gearboxSourceRejected", Boolean.TRUE) == null) {
                        Trace.log(
                            "gearbox unavailable: MMI CAN 0x134 byte 3 is not VC CAN 0x441 byte 7");
                    }

                    model.rejectGearboxDsi();
                }
                else if ("updateDynamicVehicleInfoMidFrequentViewOptions".equals(name) && valid) {
                    String text = "vehicle info view options offered: " + offered(data);

                    if (!text.equals(optionsText)) {
                        optionsText = text;
                        Trace.log(text);
                    }

                    model.setOption(
                        GaugeModel.GEARBOX,
                        state(
                            ((DynamicVehicleInfoMidFrequentViewOptions) data).gearboxOilTemperature));
                }

                break;
            case COMFORT:

                if ("updateRDKTireDisplay".equals(name)) {
                    tyres((RDKTireDisplayData) data, valid);
                }
                else if ("updateRDKViewOptions".equals(name)) {
                    model.setTyreOption(
                        valid && data != null ? state(((RDKViewOptions) data).tireDisplay) : 0);
                }

                break;
            default:
                break;
            }
        }

        private void temperature(int gauge, Object data, boolean valid) {
            CarBCTemperature temperature = (CarBCTemperature) data;
            boolean usable = valid && temperature != null && temperature.state == 1;

            model.setTemperature(
                gauge,
                usable,
                usable ? temperature.temperatureValue : 0f,
                usable && temperature.temperatureUnit != 0);
        }

        private static int state(CarViewOption option) {
            return option == null ? 0 : option.state;
        }

        private static String describe(CarViewOption option) {
            return option == null ? "none" : option.state + "/" + option.reason;
        }

        /** The names of the view options of a DSI structure that the car offers (state 2). */
        private static String offered(Object options) {
            StringBuffer names = new StringBuffer();
            Field[] fields = options.getClass().getFields();

            for (int index = 0; index < fields.length; index++) {
                try {
                    Object option = fields[index].get(options);

                    if (option instanceof CarViewOption &&
                        ((CarViewOption) option).state == OFFERED) {
                        names.append(names.length() ==
                                     0 ? "" : ", ").append(fields[index].getName());
                    }
                } catch (IllegalAccessException unreadable) {
                    names.append(names.length() == 0 ? "" : ", ").append("?");
                }
            }

            return names.toString();
        }

        private void tyres(RDKTireDisplayData data, boolean valid) {
            if (!valid
                || data == null
                || data.wheelPressures == null
                || data.wheelTemperatures == null
                || data.wheelStates == null) {
                model.setTyres(
                    false,
                    -1,
                    new int[GaugeModel.WHEELS],
                    -1,
                    new int[GaugeModel.WHEELS],
                    new int[GaugeModel.WHEELS]);

                return;
            }

            int[] pressure = {
                data.wheelPressures.frontLeft,
                data.wheelPressures.frontRight,
                data.wheelPressures.rearLeft,
                data.wheelPressures.rearRight
            };
            int[] temperature = {
                data.wheelTemperatures.frontLeft,
                data.wheelTemperatures.frontRight,
                data.wheelTemperatures.rearLeft,
                data.wheelTemperatures.rearRight
            };
            int[] state = {
                data.wheelStates.frontLeft,
                data.wheelStates.frontRight,
                data.wheelStates.rearLeft,
                data.wheelStates.rearRight
            };

            model.setTyres(
                true,
                data.wheelPressures.pressureUnit,
                pressure,
                data.wheelTemperatures.temperatureUnit,
                temperature,
                state);
        }

    }
}
