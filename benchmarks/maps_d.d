import std;

long work(long round, long n) {
    long[long] m;
    long total;

    for (long i = 0; i < n; i++) {
        m[i] = i * 3 + round;
    }
    for (long i = 0; i < n; i++) {
        if (auto v = i in m)
            total += *v;
    }
    for (long i = 0; i < n; i++) {
        if (i % 2 == 0)
            m.remove(i);
    }
    for (long i = 0; i < n; i++) {
        if (i % 2 == 1)
            m[i] = i * 5 + round;
    }
    for (long i = 0; i < n; i++) {
        if (auto v = i in m)
            total += *v;
    }

    return total;
}

void main() {
    long total;
    for (long round = 0; round < 10; round++) {
        total += work(round, 500_000);
    }
    writeln(total);
}
