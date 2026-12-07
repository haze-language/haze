import std;

fn main() {
    let n = 1000000;

    var sieve: bool[>..] = [];
    sieve.resize(n + 1, true);

    sieve[0] = false;
    sieve[1] = false;

    var i = 2;
    while i * i <= n {
        if sieve[i] {
            var j = i * i;
            while j <= n {
                sieve[j] = false;
                j += i;
            }
        }
        i++;
    }

    var count = 0;
    var k = 2;
    while k <= n {
        if sieve[k] { count++; }
        k++;
    }

    print(count);
}
