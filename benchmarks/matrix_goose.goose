import std;

fn main() {
    let side = 128;
    let cells = side * side;

    var a: i32[>..] = [];
    var b: i32[>..] = [];
    var c: i32[>..] = [];
    a.resize(cells, 0);
    b.resize(cells, 0);
    c.resize(cells, 0);

    for i in side {
        for j in side {
            a[i * side + j] = (i + j) as i32;
            b[i * side + j] = (i - j) as i32;
        }
    }

    for i in side {
        for k in side {
            let aik = a[i * side + k];
            for j in side {
                c[i * side + j] += aik * b[k * side + j];
            }
        }
    }

    print(c[0]);
    print(c[8191]);
}
