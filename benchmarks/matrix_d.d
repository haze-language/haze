import std;

void main() {
    enum side = 128;
    enum cells = side * side;

    auto a = new int[cells];
    auto b = new int[cells];
    auto c = new int[cells];

    for (int i = 0; i < side; i++) {
        for (int j = 0; j < side; j++) {
            a[i * side + j] = i + j;
            b[i * side + j] = i - j;
        }
    }

    for (int i = 0; i < side; i++) {
        for (int k = 0; k < side; k++) {
            immutable aik = a[i * side + k];
            for (int j = 0; j < side; j++) {
                c[i * side + j] += aik * b[k * side + j];
            }
        }
    }

    writeln(c[0]);
    writeln(c[8191]);
}
