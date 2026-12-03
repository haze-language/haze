hljs.registerLanguage("haze", function (hljs) {
  return {
    aliases: ["hz"],
    k: {
      keyword:
        "fn type const var contract trait impl use test extern pub pure pre post invariant match if else for in break continue return defer assert is cast trunc truncate of enum all any not",
      literal: "true false",
      type:
        "i8 i16 i32 i64 u8 u16 u32 u64 f64 bool str rune cstr ptr bytes void List Option Result Some None Success Error Self Utf8Error CStrError",
    },
    c: [
      hljs.CLCM,
      hljs.CBCM,
      hljs.QSM,
      hljs.CNM,
      {
        cN: "title",
        b: "[A-Za-z_][A-Za-z0-9_]*\\(",
        e: "\\(",
        eE: true,
        rB: true,
        r: 0,
      },
    ],
  };
});
