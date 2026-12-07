import std;

long square(long x) {
    return x * x;
}

void main() {
    long sum;
    for (long i = 0; i < 10_000_000; i++) {
        sum += square(i);
    }
    writeln(sum);
}
