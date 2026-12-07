import std;

fn main() {
    var sum: i64 = 0;
    var i: i64 = 1;
    while i < 10000000 {
        sum += (i * 7919) / 17;
        sum += (i * 3571) % 997;
        i++;
    }
    print(sum);
}
