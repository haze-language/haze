import std;

void main() {
    long a = 0;
    long b = 1;
    for (long i = 0; i < 10_000_000; i++) {
        immutable t = a + b;
        a = b;
        b = t;
    }
    writeln(a);
}
