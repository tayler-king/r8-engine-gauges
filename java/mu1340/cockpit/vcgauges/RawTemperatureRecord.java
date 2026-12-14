package cockpit.vcgauges;

import java.util.StringTokenizer;

final class RawTemperatureRecord {
    final int sourceIdentifier;
    final int timeoutMilliseconds;
    final boolean transportFresh;
    final long sequence;
    private final byte[] bytes;

    private RawTemperatureRecord(
        int sourceIdentifier,
        long sequence,
        boolean transportFresh,
        int timeoutMilliseconds,
        byte[] bytes) {
        this.sourceIdentifier = sourceIdentifier;
        this.timeoutMilliseconds = timeoutMilliseconds;
        this.transportFresh = transportFresh;
        this.sequence = sequence;
        this.bytes = bytes;
    }

    byte[] telegram() {
        return (byte[]) bytes.clone();
    }

    static RawTemperatureRecord parse(String line, int expectedIdentifier) {
        if (expectedIdentifier != 0x640 && expectedIdentifier != 0x647) {
            return null;
        }

        if (line == null || line.length() > 127 || !line.endsWith("\n")) {
            return null;
        }

        try {
            String record = line.substring(0, line.length() - 1);
            int separator = record.lastIndexOf(' ');

            if (separator < 1 || record.length() - separator != 9) {
                return null;
            }

            String payload = record.substring(0, separator);
            long checksum = hexadecimal(record.substring(separator + 1));

            if (checksum < 0 || GearboxRawFeed.checksum(payload) != checksum) {
                return null;
            }

            StringTokenizer fields = new StringTokenizer(payload, " ");

            if (fields.countTokens() != 7
                || !"VCTEMP".equals(fields.nextToken())
                || !"1".equals(fields.nextToken())
                || !Integer.toHexString(expectedIdentifier).equals(fields.nextToken())) {
                return null;
            }

            long sequence = Long.parseLong(fields.nextToken());
            int fresh = Integer.parseInt(fields.nextToken());
            int timeout = Integer.parseInt(fields.nextToken());
            String encoded = fields.nextToken();

            if (sequence < 1L
                || sequence > 0xffffffffL
                || fresh < 0
                || fresh > 1
                || timeout < 1
                || timeout > 10000
                || encoded.length() != 44) {
                return null;
            }

            byte[] bytes = new byte[22];

            for (int index = 0; index < bytes.length; index++) {
                long value = hexadecimal(encoded.substring(index * 2, index * 2 + 2));

                if (value < 0) {
                    return null;
                }

                bytes[index] = (byte) value;
            }

            int identifier = (bytes[8] & 255) | ((bytes[9] & 7) << 8);
            boolean usable =
                bytes[2] == 0
                && bytes[3] == 0
                && (bytes[6] & 255) == (expectedIdentifier == 0x640 ? 6 : 8);

            if (bytes[0] != 1
                || bytes[4] != 0
                || bytes[5] != 0
                || (bytes[11] & 128) != 0
                || identifier != expectedIdentifier
                || (fresh == 1 && !usable)) {
                return null;
            }

            return new RawTemperatureRecord(expectedIdentifier, sequence, fresh == 1, timeout,
                                            bytes);
        } catch (RuntimeException invalid) {
            return null;
        }
    }

    private static long hexadecimal(String text) {
        for (int index = 0; index < text.length(); index++) {
            char value = text.charAt(index);

            if (!(value >= '0' && value <= '9') && !(value >= 'a' && value <= 'f')) {
                return -1L;
            }
        }

        return Long.parseLong(text, 16);
    }

}
