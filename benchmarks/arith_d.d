import std;

void main() {
    long sum = 0;

    for (long i = 1; i < 10000000; i++) {
        sum += (i * 7919) / 17;
        sum += (i * 3571) % 997;
    }

    writeln(sum);
}