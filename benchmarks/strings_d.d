import std;

void main() {
    auto result = appender!string();

    for (int i = 0; i < 100000; i++) {
        result.put("hello");
    }

    writeln(result.data.length);
}