import std;

fn main() {
    var checksum: i32 = 0;
    for round in 10000 {
        var batch: i32[][>..] = [];
        for i in 64 {
            batch.push([round as i32, i as i32, 1, 2, 3, 4, 5, 6]);
        }
        for values in batch {
            for value in values {
                checksum += value;
            }
        }
    }
    print(checksum);
}
