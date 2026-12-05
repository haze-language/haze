
import std;

void main() {
    immutable int n = 1000000;

    auto sieve = new bool[n + 1];
    sieve[] = true;

    sieve[0] = false;
    sieve[1] = false;

    for (int i = 2; i <= n; i++) {
        if (i * i > n)
            break;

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
