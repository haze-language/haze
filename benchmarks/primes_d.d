import std;

void main() {
    int count = 0;
    for (int n = 2; n < 100000; n++) {
        bool prime = true;
        for (int d = 2; d < n; d++) {
            if (d * d > n)
                break;
            if (n % d == 0) {
                prime = false;
                break;
            }
        }
        if (prime)
            count++;
    }
    writeln(count);
}
