import std;

void main() {
    int checksum;

    foreach (round; 0 .. 10000) {
        int[][] batch;
        batch.reserve(64);
        foreach (i; 0 .. 64) {
            batch ~= [round, i, 1, 2, 3, 4, 5, 6];
        }
        foreach (values; batch) {
            foreach (value; values) {
                checksum += value;
            }
        }
    }

    writeln(checksum);
}
