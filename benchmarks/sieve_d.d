import std;

void main() {
    immutable n = 1_000_000;

    auto sieve = new bool[n + 1];
    sieve[] = true;

    sieve[0] = false;
    sieve[1] = false;

    for (int i = 2; i * i <= n; i++) {
        if (sieve[i]) {
            for (int j = i * i; j <= n; j += i) {
                sieve[j] = false;
            }
        }
    }

    int count = 0;

    for (int i = 2; i <= n; i++) {
        if (sieve[i])
            count++;
    }

    writeln(count);
}
