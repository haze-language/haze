import std;

void main() {
    auto values = new int[5000];

    for (int i = 0; i < values.length; i++) {
        values[i] = (i * 7919 + 104729) % 100003;
    }

    foreach (i; 0 .. values.length) {
        for (int j = 0; j < values.length - i - 1; j++) {
            if (values[j] > values[j + 1]) {
                immutable t = values[j];
                values[j] = values[j + 1];
                values[j + 1] = t;
            }
        }
    }

    writeln(values[0]);
    writeln(values[$ - 1]);
}
