import java.util.Enumeration;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;

/**
 * Loads every class of a patch archive and links it, which makes a JVM started with -Xverify:all
 * verify its byte code (the unit's JVM verifies the classes of its boot class path archives the
 * same way).
 */
public class VerifyArchive {
    public static void main(String[] arguments) throws Exception {
        ZipFile archive = new ZipFile(arguments[0]);
        int count = 0;

        for (Enumeration entries = archive.entries(); entries.hasMoreElements(); ) {
            String name = ((ZipEntry) entries.nextElement()).getName();

            if (name.endsWith(".class")) {
                Class loaded =
                    Class.forName(
                        name.substring(0, name.length() - 6).replace('/', '.'),
                        false,
                        VerifyArchive.class.getClassLoader());

                loaded.getDeclaredMethods(); // linking verifies
                count++;
            }
        }

        System.out.println(count + " classes load and verify");
    }

}
