import std;

fn main() {
    var result: u8[>..] = [];
    for i in 100000 {
        result.append("hello");
    }
    print(result.len);
}
