import std;

fn main() {
    var count = 0;
    var n = 2;
    while n < 100000 {
        var prime = true;
        var d = 2;
        while d < n {
            if d * d > n { break; }
            if n % d == 0 {
                prime = false;
                break;
            }
            d++;
        }
        if prime { count++; }
        n++;
    }
    print(count);
}
