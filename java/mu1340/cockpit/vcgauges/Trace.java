package cockpit.vcgauges;

import java.io.FileOutputStream;

/** What the gauges do, in a file a shell script can read: the unit switches its own log off. */
public final class Trace {
    /**
     * The unit's RAM file systems, emptied by a restart; the installer script copies the file to the
     * SD card.
     */
    private static final String[] FILES = {
        "/dev/shmem/vc-carplay-gauges.log", "/tmp/vc-carplay-gauges.log"
    };

    private static final int LIMIT = 49152;
    private static final long START = System.currentTimeMillis();
    private static int written;
    private static int file;
    private static String state = "no line yet";

    private Trace() {
    }

    /**
     * Appends a line, with the milliseconds since the first one; never fails and stops at a size
     * limit.
     */
    public static synchronized void log(String text) {
        if (written >= LIMIT) {
            return;
        }

        String line = (System.currentTimeMillis() - START) + " " + text + "\n";

        System.out.print("VcGauges " + line);

        while (file < FILES.length) {
            try {
                FileOutputStream out = new FileOutputStream(FILES[file], true);

                try {
                    out.write(line.getBytes());
                } finally {
                    out.close();
                }

                written += line.length();
                state = "written to " + FILES[file];

                return;
            } catch (Throwable failure) {
                state = "cannot write " + FILES[file] + ": " + failure;
                file++;
            }
        }

        written = LIMIT;
    }

    public static synchronized String state() {
        return state;
    }

}
