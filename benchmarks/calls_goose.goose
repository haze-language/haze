import std;

fn square(x: i64) -> i64 { x * x }

fn main() {
    var sum: i64 = 0;
    var i: i64 = 0;
    while i < 10000000 {
        sum += square(i);
        i++;
    }
    print(sum);
}
