package cockpit.vcgauges;

final class RawTemperatureSequence {
    private final int sourceIdentifier;
    private RawTemperatureRecord previous;
    private long receivedMilliseconds;
    private boolean live;

    RawTemperatureSequence(int sourceIdentifier) {
        if (sourceIdentifier != 0x640 && sourceIdentifier != 0x647) {
            throw new IllegalArgumentException();
        }

        this.sourceIdentifier = sourceIdentifier;
    }

    synchronized boolean offer(String line, long milliseconds) {
        RawTemperatureRecord record = RawTemperatureRecord.parse(line, sourceIdentifier);

        if (record == null || milliseconds < 0L) {
            live = false;

            return false;
        }

        if (previous == null) {
            previous = record;

            return true;
        }

        long advance = (record.sequence - previous.sequence) & 0xffffffffL;

        if (advance >= 0x80000000L) {
            live = false;

            return false;
        }

        if (advance != 0L) {
            previous = record;
            receivedMilliseconds = milliseconds;
            live = record.transportFresh;

            return true;
        }

        if (!record.transportFresh) {
            previous = record;
            live = false;

            return true;
        }

        byte[] incoming = record.telegram();
        byte[] original = previous.telegram();

        if (!previous.transportFresh ||
            record.timeoutMilliseconds != previous.timeoutMilliseconds) {
            live = false;

            return false;
        }

        for (int index = 0; index < incoming.length; index++) {
            if (incoming[index] != original[index]) {
                live = false;

                return false;
            }
        }

        return true;
    }

    synchronized RawTemperatureRecord current(long milliseconds) {
        if (previous == null || !live) {
            return null;
        }

        if (milliseconds < receivedMilliseconds
            || milliseconds - receivedMilliseconds >= previous.timeoutMilliseconds) {
            live = false;

            return null;
        }

        return previous;
    }

}
