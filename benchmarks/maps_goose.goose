import std;
import dictionary;

fn work(round: i64, n: i64) -> i64 {
    var m = dictionary<i64, i64> {};
    var total: i64 = 0;
    for i in n {
        insert(m, i, i * 3 + round);
    }
    for i in n {
        let v = get(m, i);
        if v { total += v; }
    }
    for i in n {
        if i % 2 == 0 {
            remove(m, i);
        }
    }
    for i in n {
        if i % 2 == 1 {
            insert(m, i, i * 5 + round);
        }
    }
    for i in n {
        let v = get(m, i);
        if v { total += v; }
    }
    return total;
}

fn main() {
    var total: i64 = 0;
    for round in 10 {
        total += work(round, 500000);
    }
    print(total);
}
