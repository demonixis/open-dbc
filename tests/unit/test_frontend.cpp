#include <doctest/doctest.h>

#include "language/frontend.hpp"
#include "vm/compiler.hpp"
#include "vm/verifier.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace
{
    std::shared_ptr<const dbc::language::SourceDocument> Source(std::string Text,
                                                                dbc::language::LanguageProfile Profile,
                                                                std::string Path = "test.dba")
    {
        return std::make_shared<const dbc::language::SourceDocument>(
            dbc::language::SourceDocument{std::filesystem::path(std::move(Path)), std::move(Text), Profile});
    }

    bool HasCode(const dbc::language::Program& Program, std::string_view Code)
    {
        return std::any_of(Program.Diagnostics.begin(), Program.Diagnostics.end(),
                           [&](const auto& Value) { return Value.Code == Code; });
    }

    std::string ReadAll(const std::filesystem::path& Path)
    {
        std::ifstream Input(Path, std::ios::binary);
        return {std::istreambuf_iterator<char>(Input), std::istreambuf_iterator<char>()};
    }

    std::string Repeat(std::string_view Text, std::size_t Count)
    {
        std::string Result;
        for (std::size_t Index = 0; Index < Count; ++Index)
            Result += Text;
        return Result;
    }

    // Each shape nests Depth levels deep under the shared statement and expression budget.
    std::vector<std::string> NestedPrograms(std::size_t Depth)
    {
        std::string Loops;
        for (std::size_t Index = 0; Index < Depth; ++Index)
            Loops += "for i" + std::to_string(Index) + " = 1 to 1\n";
        Loops += "x = 1\n";
        for (std::size_t Index = Depth; Index > 0; --Index)
            Loops += "next i" + std::to_string(Index - 1) + "\n";
        return {
            "x = " + Repeat("(", Depth) + "1" + Repeat(")", Depth) + "\n",
            "x = 1" + Repeat("+1", Depth) + "\n",
            "x = " + Repeat("- ", Depth) + "1\n",
            "x = " + Repeat("abs(", Depth) + "1" + Repeat(")", Depth) + "\n",
            Loops,
            Repeat("if x = 0 then ", Depth) + "x = 1\n",
            Repeat("if x = 0\n", Depth / 2) + "x = " + Repeat("(", Depth - Depth / 2) + "1" +
                Repeat(")", Depth - Depth / 2) + "\n" + Repeat("endif\n", Depth / 2),
        };
    }

    struct NestedBuild
    {
        std::vector<std::string> Codes{};
        bool Lowered = false;
    };

    NestedBuild BuildNested(const std::string& Text)
    {
        NestedBuild Result;
        const dbc::language::Program Program =
            dbc::language::Compile(Source(Text + "y = 2\n", dbc::language::LanguageProfile::DbPro));
        for (const auto& Diagnostic : Program.Diagnostics)
            Result.Codes.push_back(Diagnostic.Code);
        if (!Program.HasErrors())
        {
            const dbc::vm::CompileResult Lowered = dbc::vm::Lower(Program);
            Result.Lowered = Lowered.Success() && dbc::vm::Verify(*Lowered.Bytecode).Success();
        }
        return Result;
    }

    // macOS gives secondary threads 512 KB of stack, the least of the supported hosts, and the Studio
    // builds exports on such a thread. AddressSanitizer frames are larger, so it builds in place.
    std::vector<NestedBuild> BuildOnSecondaryThread(const std::vector<std::string>& Programs)
    {
        std::vector<NestedBuild> Results;
        const auto Build = [&]
        {
            for (const std::string& Text : Programs)
                Results.push_back(BuildNested(Text));
        };
#if defined(__SANITIZE_ADDRESS__)
        Build();
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
        Build();
#else
        std::thread(Build).join();
#endif
#else
        std::thread(Build).join();
#endif
        return Results;
    }
} // namespace

TEST_CASE("Lexer spans are stable across CRLF and comments")
{
    const auto Document = Source("x = 1\r\nrem ignored\r\nprint \"ok\"\n", dbc::language::LanguageProfile::Dbc);
    const dbc::language::Program Program = dbc::language::LexAndParse(Document);
    REQUIRE_FALSE(Program.Tokens.empty());
    CHECK(Program.Tokens.front().Span.Begin.Line == 1);
    CHECK(Program.Tokens.front().Span.Begin.Column == 1);
    const auto Print = std::find_if(Program.Tokens.begin(), Program.Tokens.end(), [&](const auto& Value)
                                    { return dbc::language::Lexeme(*Document, Value.Span) == "print"; });
    REQUIRE(Print != Program.Tokens.end());
    CHECK(Print->Span.Begin.Line == 3);
    CHECK(Print->Span.Begin.Column == 1);
    CHECK(Program.Statements.size() == 2);
}

TEST_CASE("Historical profiles reject Professional lexical forms in Classic")
{
    const dbc::language::Program Classic =
        dbc::language::Compile(Source("x = %1011\ny = 1 << 2\n", dbc::language::LanguageProfile::Dbc));
    CHECK(HasCode(Classic, "DBC1002"));
    CHECK(HasCode(Classic, "DBC1007"));

    const dbc::language::Program Professional =
        dbc::language::Compile(Source("x = %1011\ny = 1 << 2\n", dbc::language::LanguageProfile::DbPro, "test.dba"));
    CHECK_FALSE(HasCode(Professional, "DBC1002"));
    CHECK_FALSE(HasCode(Professional, "DBC1007"));
}

TEST_CASE("Classic accepts its historical operator spellings and DBPro does not")
{
    const std::string Text = "a = 1\n"
                             "if a => 1 then a = 2\n"
                             "if a =< 1 then a = 3\n"
                             "if a !-8 then a = 4\n"
                             "if a > 0 & a < 9 then a = 5\n";
    const dbc::language::Program Classic = dbc::language::Compile(Source(Text, dbc::language::LanguageProfile::Dbc));
    for (const auto& Diagnostic : Classic.Diagnostics)
        INFO(dbc::language::FormatDiagnostic(*Classic.Source, Diagnostic));
    CHECK_FALSE(Classic.HasErrors());
    REQUIRE(Classic.Statements.size() == 5);
    CHECK(Classic.Statements[1].Expressions.front()->Text == ">=");
    CHECK(Classic.Statements[2].Expressions.front()->Text == "<=");
    CHECK(Classic.Statements[3].Expressions.front()->Text == "<>");
    CHECK(Classic.Statements[4].Expressions.front()->Text == "AND");

    CHECK(dbc::language::Compile(Source(Text, dbc::language::LanguageProfile::DbPro)).HasErrors());
}

TEST_CASE("Classic ends an assignment with a semicolon and keeps it as a PRINT list mark")
{
    const dbc::language::Program Classic = dbc::language::Compile(Source("a=1; b#=2.5; c=3;\n"
                                                                         "dim d(2)\n"
                                                                         "d(1)=4; zrotate camera 5\n"
                                                                         "if a=1 then a=2; b#=3.5\n"
                                                                         "print a;b#;\n",
                                                                         dbc::language::LanguageProfile::Dbc));
    for (const auto& Diagnostic : Classic.Diagnostics)
        INFO(dbc::language::FormatDiagnostic(*Classic.Source, Diagnostic));
    CHECK_FALSE(Classic.HasErrors());
    REQUIRE(Classic.Statements.size() == 8);
    REQUIRE(Classic.Statements[6].Body.size() == 2);
    CHECK(Classic.Statements[7].Expressions.size() == 2);
    CHECK(Classic.Statements[7].ContinuesPrint);

    CHECK(dbc::language::Compile(Source("a=1; b=2\n", dbc::language::LanguageProfile::DbPro)).HasErrors());
}

TEST_CASE("Classic IF lines mix block and inline forms")
{
    const dbc::language::Program Classic =
        dbc::language::Compile(Source("x=1 : y=2\n"
                                      "if x=1 : y=3 : if y>2 then y=2 : endif\n"
                                      "if y=2 : y=4 : if x=9 then x=0\n"
                                      "if y=5 then y=6 : endif\n"
                                      "if x=1 : if y=1 : y=2 : endif : if y=2 then y=3 : y=4 : endif\n",
                                      dbc::language::LanguageProfile::Dbc));
    for (const auto& Diagnostic : Classic.Diagnostics)
        INFO(dbc::language::FormatDiagnostic(*Classic.Source, Diagnostic));
    CHECK_FALSE(Classic.HasErrors());
    REQUIRE(Classic.Statements.size() == 5);
    CHECK(Classic.Statements[2].Body.size() == 2);
    REQUIRE(Classic.Statements[3].Body.size() == 3);
    // The inline IF on the block's last line keeps everything up to the ENDIF.
    CHECK(Classic.Statements[3].Body[2].Body.size() == 1);

    CHECK(dbc::language::Compile(Source("if a=1 : if b=1 then c=1 : endif\n", dbc::language::LanguageProfile::DbPro))
              .HasErrors());
}

TEST_CASE("Classic runs whole blocks inside an inline THEN")
{
    const dbc::language::Program Classic =
        dbc::language::Compile(Source("a=1\n"
                                      "if a=1 then for f=1 to 3 : print f : next f\n"
                                      "if a=1 then for f=1 to 3 : print f : next f : a=2\n"
                                      "if a=1 then while a<3 : inc a : endwhile else a=9\n",
                                      dbc::language::LanguageProfile::Dbc));
    for (const auto& Diagnostic : Classic.Diagnostics)
        INFO(dbc::language::FormatDiagnostic(*Classic.Source, Diagnostic));
    CHECK_FALSE(Classic.HasErrors());
    REQUIRE(Classic.Statements.size() == 4);
    REQUIRE(Classic.Statements[1].Body.size() == 1);
    CHECK(Classic.Statements[1].Body.front().Kind == dbc::language::StatementKind::For);
    CHECK(Classic.Statements[2].Body.size() == 2);
    CHECK(Classic.Statements[3].Body.front().Kind == dbc::language::StatementKind::While);
    CHECK(Classic.Statements[3].ElseBody.size() == 1);
    CHECK(dbc::vm::Lower(Classic).Success());

    const dbc::language::Program Open = dbc::language::Compile(
        Source("if 1=1 then for f=1 to 3 : print f\nprint 2\n", dbc::language::LanguageProfile::Dbc));
    CHECK(HasCode(Open, "DBC1203"));
    CHECK(Open.Statements.size() == 2);

    CHECK(dbc::language::Compile(
              Source("if 1=1 then for f=1 to 3 : print f : next f\n", dbc::language::LanguageProfile::DbPro))
              .HasErrors());
}

TEST_CASE("A Classic variable or array may share a command's name")
{
    const dbc::language::Program Classic = dbc::language::Compile(Source("sync=0 : dir=rnd(4)\n"
                                                                         "if sync=0 and dir>=0 then sync=1\n"
                                                                         "sync\n"
                                                                         "dim ink(3)\n"
                                                                         "ink(1)=200\n"
                                                                         "ink rgb(ink(1),0,0),0\n",
                                                                         dbc::language::LanguageProfile::Dbc));
    for (const auto& Diagnostic : Classic.Diagnostics)
        INFO(dbc::language::FormatDiagnostic(*Classic.Source, Diagnostic));
    CHECK_FALSE(Classic.HasErrors());
    REQUIRE(Classic.Statements.size() == 7);
    CHECK(Classic.Statements[0].Kind == dbc::language::StatementKind::Assignment);
    CHECK(Classic.Statements[3].Kind == dbc::language::StatementKind::Command);
    CHECK(Classic.Statements[5].Kind == dbc::language::StatementKind::Assignment);
    CHECK(Classic.Statements[6].Kind == dbc::language::StatementKind::Command);
    CHECK(dbc::vm::Lower(Classic).Success());

    // A parenthesised first argument still calls the command when no such array exists.
    const dbc::language::Program Command =
        dbc::language::Compile(Source("print (1)=1\n", dbc::language::LanguageProfile::Dbc));
    REQUIRE_FALSE(Command.HasErrors());
    CHECK(Command.Statements.front().Kind == dbc::language::StatementKind::Command);

    CHECK(dbc::language::Compile(Source("sync=1\n", dbc::language::LanguageProfile::DbPro)).HasErrors());
}

TEST_CASE("Classic tolerates the array and call slips its shipped programs contain")
{
    const dbc::language::Program Classic = dbc::language::Compile(Source("dim map(2,2)\n"
                                                                         "dim map(3,3)\n"
                                                                         "dim objects#(1,1)\n"
                                                                         "undim objects(1,1)\n"
                                                                         "dim int(2,2)\n"
                                                                         "x=int(1.5)\n"
                                                                         "int(1,1)=x\n"
                                                                         "map(1,1)=abs(1\n",
                                                                         dbc::language::LanguageProfile::Dbc));
    for (const auto& Diagnostic : Classic.Diagnostics)
        INFO(dbc::language::FormatDiagnostic(*Classic.Source, Diagnostic));
    CHECK_FALSE(Classic.HasErrors());
    CHECK(HasCode(Classic, "DBC2050"));
    CHECK(HasCode(Classic, "DBC1109"));
    CHECK(dbc::vm::Lower(Classic).Success());

    const dbc::language::Program Redim =
        dbc::language::Compile(Source("dim map(2)\ndim map(2,2)\n", dbc::language::LanguageProfile::Dbc));
    CHECK(HasCode(Redim, "DBC2019"));

    const dbc::language::Program Unknown =
        dbc::language::Compile(Source("dim map(2,2)\nx=map(1)\n", dbc::language::LanguageProfile::Dbc));
    CHECK(HasCode(Unknown, "DBC2031"));

    const dbc::language::Program Professional = dbc::language::Compile(
        Source("dim map(2)\ndim map(3)\ndim map(2,2)\nundim nothing(1)\nx=abs(1\n",
               dbc::language::LanguageProfile::DbPro));
    // DBPro resizes an array dimensioned again; only a change of rank or type is a duplicate.
    REQUIRE(Professional.Diagnostics.size() >= 1);
    CHECK(std::count_if(Professional.Diagnostics.begin(), Professional.Diagnostics.end(),
                        [](const auto& Diagnostic) { return Diagnostic.Code == "DBC2019"; }) == 1);
    CHECK(HasCode(Professional, "DBC2048"));
    CHECK(HasCode(Professional, "DBC1106"));
}

TEST_CASE("Classic BREAK ends the program")
{
    const dbc::language::Program Classic =
        dbc::language::Compile(Source("if 1=1 then break\n", dbc::language::LanguageProfile::Dbc));
    REQUIRE_FALSE(Classic.HasErrors());
    REQUIRE(Classic.Statements.front().Body.size() == 1);
    CHECK(Classic.Statements.front().Body.front().Kind == dbc::language::StatementKind::End);

    CHECK(HasCode(dbc::language::Compile(Source("break 1\n", dbc::language::LanguageProfile::Dbc)), "DBC2014"));
}

TEST_CASE("A Classic function may GOSUB and RETURN from its own label")
{
    const std::string Text = "function f()\n"
                             "  gosub sub\n"
                             "  exitfunction\n"
                             "sub:\n"
                             "  print 1\n"
                             "return\n"
                             "endfunction\n";
    const dbc::language::Program Classic = dbc::language::Compile(Source(Text, dbc::language::LanguageProfile::Dbc));
    for (const auto& Diagnostic : Classic.Diagnostics)
        INFO(dbc::language::FormatDiagnostic(*Classic.Source, Diagnostic));
    REQUIRE_FALSE(Classic.HasErrors());
    const dbc::vm::CompileResult Lowered = dbc::vm::Lower(Classic);
    REQUIRE(Lowered.Success());
    CHECK(dbc::vm::Verify(*Lowered.Bytecode).Success());

    CHECK(HasCode(dbc::language::Compile(Source(Text, dbc::language::LanguageProfile::DbPro)), "DBC2011"));
}

TEST_CASE("A parse error does not hide the names an include declares")
{
    const auto Loader = [](const dbc::language::SourceDocument& Parent, const std::filesystem::path& Path, std::string&)
    { return Source("function shared()\nendfunction 1\n", Parent.Profile, Path.string()); };
    const dbc::language::Program Program = dbc::language::Compile(
        Source("#include \"shared.dba\"\nx = )\ny = shared()\n", dbc::language::LanguageProfile::Dbc), {}, Loader);
    CHECK(Program.HasErrors());
    CHECK_FALSE(HasCode(Program, "DBC2035"));
}

TEST_CASE("REMSTART blocks are comments and must be closed")
{
    const auto Open = Source("print 1\nremstart\nprint 2\n", dbc::language::LanguageProfile::Dbc);
    const dbc::language::Program Unclosed = dbc::language::LexAndParse(Open);
    CHECK(HasCode(Unclosed, "DBC1008"));
    CHECK(Unclosed.Statements.size() == 1);

    const dbc::language::Program Closed =
        dbc::language::Compile(Source("print 1\nremstart trailing words\nprint 2\n  REMEND more words\nprint 3\n",
                                      dbc::language::LanguageProfile::Dbc));
    REQUIRE_FALSE(Closed.HasErrors());
    CHECK(Closed.Statements.size() == 2);
}

TEST_CASE("Operator keywords end a name and a keyword before ':' is never a label")
{
    const dbc::language::Program Program = dbc::language::Compile(Source("dim b(3)\n"
                                                                         "c = 1\n"
                                                                         "if c and b(1) then print 1\n"
                                                                         "x = c or mousex()\n"
                                                                         "print : print 2\n"
                                                                         "if c=1:exit:endif\n"
                                                                         "target:\n"
                                                                         "r = 1 : print \"r=\";r\n",
                                                                         dbc::language::LanguageProfile::Dbc),
                                                                  {.RejectUnsupported = false});
    REQUIRE_FALSE(Program.HasErrors());
    const std::size_t Labels = static_cast<std::size_t>(
        std::count_if(Program.Statements.begin(), Program.Statements.end(),
                      [](const auto& Value) { return Value.Kind == dbc::language::StatementKind::Label; }));
    CHECK(Labels == 1);

    const dbc::language::Program Unknown =
        dbc::language::Compile(Source("set image colorkey 255,0,255\n", dbc::language::LanguageProfile::Dbc));
    REQUIRE(Unknown.HasErrors());
    CHECK(Unknown.Diagnostics.front().Message.find("SET IMAGE COLORKEY") != std::string::npos);
}

TEST_CASE("Function return types come from ENDFUNCTION and names inside functions are local")
{
    const dbc::language::Program Program = dbc::language::Compile(Source("a$ = first(\"xy\")\n"
                                                                         "h# = half(3)\n"
                                                                         "x = 1\n"
                                                                         "touch()\n"
                                                                         "end\n"
                                                                         "function first(s$)\n"
                                                                         "t$ = left$(s$, 1)\n"
                                                                         "endfunction t$\n"
                                                                         "function half(v)\n"
                                                                         "endfunction v / 2.0\n"
                                                                         "function touch()\n"
                                                                         "x = 10\n"
                                                                         "endfunction\n",
                                                                         dbc::language::LanguageProfile::Dbc));
    REQUIRE_FALSE(Program.HasErrors());
    REQUIRE(Program.Functions.size() == 3);
    CHECK(Program.Functions[0].ReturnType.Kind == dbc::language::TypeKind::String);
    CHECK(Program.Functions[1].ReturnType.Kind == dbc::language::TypeKind::Real);
    REQUIRE(Program.Functions[2].ImplicitLocals.size() == 1);
    CHECK(Program.Functions[2].ImplicitLocals.front().first == "X");

    const dbc::language::Program Mismatch = dbc::language::Compile(Source("end\n"
                                                                          "function broken(v)\n"
                                                                          "if v then exitfunction \"text\"\n"
                                                                          "endfunction 1\n",
                                                                          dbc::language::LanguageProfile::Dbc));
    CHECK(HasCode(Mismatch, "DBC2041"));
}

TEST_CASE("Function return contracts are profile-specific and cover every return site")
{
    const dbc::language::Program Classic = dbc::language::Compile(Source("value$ = choose(1)\n"
                                                                         "end\n"
                                                                         "function choose(flag)\n"
                                                                         "if flag then exitfunction \"early\"\n"
                                                                         "endfunction \"final\"\n",
                                                                         dbc::language::LanguageProfile::Dbc));
    REQUIRE_FALSE(Classic.HasErrors());
    CHECK(Classic.Functions.front().ReturnType.Kind == dbc::language::TypeKind::String);

    const dbc::language::Program DbProString =
        dbc::language::Compile(Source("value$ = choose$(1)\n"
                                      "end\n"
                                      "function choose$(flag as integer)\n"
                                      "if flag then exitfunction \"early\"\n"
                                      "endfunction \"final\"\n",
                                      dbc::language::LanguageProfile::DbPro, "returns.dba"));
    REQUIRE_FALSE(DbProString.HasErrors());
    CHECK(DbProString.Functions.front().ReturnType.Kind == dbc::language::TypeKind::String);

    const dbc::language::Program MissingSuffix = dbc::language::Compile(Source(
        "end\nfunction text()\nendfunction \"value\"\n", dbc::language::LanguageProfile::DbPro, "missing_suffix.dba"));
    CHECK(HasCode(MissingSuffix, "DBC2041"));

    const dbc::language::Program WrongSuffix = dbc::language::Compile(
        Source("end\nfunction number$()\nendfunction 42\n", dbc::language::LanguageProfile::DbPro, "wrong_suffix.dba"));
    CHECK(HasCode(WrongSuffix, "DBC2041"));

    const dbc::language::Program Mixed = dbc::language::Compile(
        Source("end\nfunction mixed(flag)\nif flag then exitfunction \"value\"\nendfunction 42\n",
               dbc::language::LanguageProfile::Dbc));
    CHECK(HasCode(Mixed, "DBC2041"));

    const dbc::language::Program MixedDbProNumeric = dbc::language::Compile(
        Source("end\nfunction mixed(flag as integer)\nif flag then exitfunction 1\nendfunction 1.5\n",
               dbc::language::LanguageProfile::DbPro, "mixed_numeric.dba"));
    CHECK(HasCode(MixedDbProNumeric, "DBC2041"));
}

TEST_CASE("Function return inference uses catalogue builtin result types")
{
    for (const auto Profile : {dbc::language::LanguageProfile::Dbc, dbc::language::LanguageProfile::DbPro})
    {
        const dbc::language::Program Program = dbc::language::Compile(Source("end\n"
                                                                             "function lengthOrZero(flag)\n"
                                                                             "if flag then exitfunction 0\n"
                                                                             "endfunction len(\"abc\")\n"
                                                                             "function timeOrZero(flag)\n"
                                                                             "if flag then exitfunction timer()\n"
                                                                             "endfunction 0\n"
                                                                             "function lengthOrTime(flag)\n"
                                                                             "if flag then exitfunction len(\"abc\")\n"
                                                                             "endfunction timer()\n",
                                                                             Profile));
        for (const auto& Diagnostic : Program.Diagnostics)
            INFO(dbc::language::FormatDiagnostic(*Program.Source, Diagnostic));
        REQUIRE_FALSE(Program.HasErrors());
        REQUIRE(Program.Functions.size() == 3);
        for (const auto& Function : Program.Functions)
            CHECK(Function.ReturnType.Kind == dbc::language::TypeKind::Integer);
        const dbc::vm::CompileResult Lowered = dbc::vm::Lower(Program);
        REQUIRE(Lowered.Success());
        CHECK(dbc::vm::Verify(*Lowered.Bytecode).Success());
    }

    const std::string Mixed = "end\n"
                              "function mixed(flag)\n"
                              "if flag then exitfunction timer()\n"
                              "endfunction 1.5\n";
    const dbc::language::Program Classic = dbc::language::Compile(Source(Mixed, dbc::language::LanguageProfile::Dbc));
    REQUIRE_FALSE(Classic.HasErrors());
    CHECK(Classic.Functions.front().ReturnType.Kind == dbc::language::TypeKind::Real);
    CHECK(HasCode(dbc::language::Compile(Source(Mixed, dbc::language::LanguageProfile::DbPro)), "DBC2041"));
}

TEST_CASE("Reserved words function names and XOR obey only the active profile")
{
    const dbc::language::Program ClassicLabel =
        dbc::language::Compile(Source("local:\nprint 1\n", dbc::language::LanguageProfile::Dbc));
    REQUIRE_FALSE(ClassicLabel.HasErrors());
    REQUIRE(ClassicLabel.Statements.size() == 2);
    CHECK(ClassicLabel.Statements.front().Kind == dbc::language::StatementKind::Label);

    const dbc::language::Program DbProXor =
        dbc::language::Compile(Source("print 7 xor 3\n", dbc::language::LanguageProfile::DbPro, "xor.dba"));
    REQUIRE_FALSE(DbProXor.HasErrors());
    REQUIRE_FALSE(DbProXor.Statements.empty());
    REQUIRE_FALSE(DbProXor.Statements.front().Expressions.empty());
    CHECK(DbProXor.Statements.front().Expressions.front()->Text == "XOR");

    const dbc::language::Program ClassicXor =
        dbc::language::Compile(Source("print 7 xor 3\n", dbc::language::LanguageProfile::Dbc));
    CHECK(ClassicXor.HasErrors());

    const dbc::language::Program ClassicDbProCommand =
        dbc::language::Compile(Source("make matrix4 1\n", dbc::language::LanguageProfile::Dbc));
    REQUIRE(ClassicDbProCommand.HasErrors());
    REQUIRE(ClassicDbProCommand.Statements.size() == 1);
    CHECK(ClassicDbProCommand.Statements.front().Name == "MAKE MATRIX4");
    CHECK(ClassicDbProCommand.Statements.front().Expressions.empty());
}

TEST_CASE("A multiword command beginning with EXIT is never swallowed by the EXIT statement")
{
    const dbc::language::Program Program =
        dbc::language::Compile(Source("exit prompt \"leave?\", \"caption\"\n", dbc::language::LanguageProfile::Dbc));
    REQUIRE_FALSE(Program.HasErrors());
    REQUIRE(Program.Statements.size() == 1);
    CHECK(Program.Statements.front().Kind == dbc::language::StatementKind::Command);
    CHECK(Program.Statements.front().Name == "EXIT PROMPT");
}

TEST_CASE("Video commands compile in both profiles while DBPro DVD playback remains unsupported")
{
    const std::string Text = "load animation \"clip.avi\", 1\nprint animation exist(1)\n";
    for (const auto Profile : {dbc::language::LanguageProfile::Dbc, dbc::language::LanguageProfile::DbPro})
        CHECK_FALSE(dbc::language::Compile(Source(Text, Profile, "video.dba")).HasErrors());

    const dbc::language::Program Professional =
        dbc::language::Compile(Source("load dvd animation 1\n", dbc::language::LanguageProfile::DbPro, "video.dba"));
    CHECK(HasCode(Professional, "DBC2043"));
    CHECK_FALSE(std::any_of(Professional.Diagnostics.begin(), Professional.Diagnostics.end(), [](const auto& Diagnostic)
                            { return Diagnostic.Message.find("Unknown") != std::string::npos; }));
}

TEST_CASE("Arrays and scalars share a spelling and array commands take free markers")
{
    const dbc::language::Program Program = dbc::language::Compile(Source("dim x#(5)\n"
                                                                         "x# = x#(2)\n"
                                                                         "dim map(2,2)\n"
                                                                         "load array \"m.dat\", map(0)\n"
                                                                         "undim map(0)\n"
                                                                         "print late(1)\n"
                                                                         "dim late(3)\n",
                                                                         dbc::language::LanguageProfile::Dbc));
    CHECK_FALSE(Program.HasErrors());
}

TEST_CASE("Parser builds structured control-flow AST")
{
    const dbc::language::Program Program = dbc::language::LexAndParse(Source("for i = 1 to 3\n"
                                                                             "  if i > 1\n"
                                                                             "    print i\n"
                                                                             "  else\n"
                                                                             "    print 0\n"
                                                                             "  endif\n"
                                                                             "next i\n",
                                                                             dbc::language::LanguageProfile::Dbc));
    REQUIRE_FALSE(Program.HasErrors());
    REQUIRE(Program.Statements.size() == 1);
    CHECK(Program.Statements.front().Kind == dbc::language::StatementKind::For);
    REQUIRE(Program.Statements.front().Body.size() == 1);
    const auto& If = Program.Statements.front().Body.front();
    CHECK(If.Kind == dbc::language::StatementKind::If);
    CHECK(If.Body.size() == 1);
    CHECK(If.ElseBody.size() == 1);
}

TEST_CASE("The '..' operator belongs to the DBPro profile")
{
    const std::string Text = "a = 5\nr = a .. 3\n";
    CHECK_FALSE(dbc::language::Compile(Source(Text, dbc::language::LanguageProfile::DbPro, "dots.dba")).HasErrors());
    CHECK(HasCode(dbc::language::Compile(Source(Text, dbc::language::LanguageProfile::Dbc, "dots.dba")), "DBC1007"));
}

TEST_CASE("Classic has neither // comments nor DIV")
{
    CHECK(dbc::language::Compile(Source("a = 7 // 2\n", dbc::language::LanguageProfile::Dbc, "slash.dba")).HasErrors());
    CHECK(dbc::language::Compile(Source("a = 7 div 2\n", dbc::language::LanguageProfile::Dbc, "div.dba")).HasErrors());
}

TEST_CASE("DBPro pointer dereference reports one dedicated diagnostic per statement")
{
    const dbc::language::Program Program = dbc::language::Compile(
        Source("*target = 42\nvalue = *target + 1\nprint *target\n", dbc::language::LanguageProfile::DbPro, "pointer.dba"));
    REQUIRE(Program.Diagnostics.size() == 3);
    for (const auto& Diagnostic : Program.Diagnostics)
        CHECK(Diagnostic.Code == "DBC1110");
}

TEST_CASE("ELSEIF is not a DBPro keyword")
{
    const std::string Text = "if 0\n"
                             "  print 0\n"
                             "elseif 1\n"
                             "  print 1\n"
                             "endif\n";
    for (const auto Profile : {dbc::language::LanguageProfile::DbPro, dbc::language::LanguageProfile::Dbc})
        CHECK(dbc::language::Compile(Source(Text, Profile, "elseif.dba")).HasErrors());
}

TEST_CASE("Binder resolves scopes arrays UDTs functions and numeric conversions")
{
    dbc::language::Program Program = dbc::language::Compile(Source("type Point\n"
                                                                   "  x as float\n"
                                                                   "endtype\n"
                                                                   "dim p as Point\n"
                                                                   "p.x = 1.5\n"
                                                                   "dim values(3) as integer\n"
                                                                   "values(1) = 2\n"
                                                                   "function Add#(a as float, b as integer)\n"
                                                                   "  local value# = a + b\n"
                                                                   "  exitfunction value#\n"
                                                                   "endfunction\n"
                                                                   "print Add#(p.x, values(1))\n",
                                                                   dbc::language::LanguageProfile::DbPro, "typed.dba"));
    for (const auto& Diagnostic : Program.Diagnostics)
    {
        INFO(dbc::language::FormatDiagnostic(*Program.Source, Diagnostic));
    }
    CHECK_FALSE(Program.HasErrors());
    CHECK(Program.IsBound);
    REQUIRE(Program.Functions.size() == 1);
    CHECK(Program.Functions.front().ReturnType.Kind == dbc::language::TypeKind::Real);
}

TEST_CASE("Builtin results carry their explicit catalogue return type")
{
    const dbc::language::Program Program = dbc::language::Compile(Source("whole = sin(0.5)\n"
                                                                         "precise# = timer()\n"
                                                                         "text$ = str$(1.5)\n",
                                                                         dbc::language::LanguageProfile::Dbc));
    for (const auto& Diagnostic : Program.Diagnostics)
        INFO(dbc::language::FormatDiagnostic(*Program.Source, Diagnostic));
    REQUIRE_FALSE(Program.HasErrors());
    REQUIRE(Program.Statements.size() == 3);

    const auto& Whole = Program.Statements[0];
    REQUIRE(Whole.Expressions.size() == 2);
    CHECK(Whole.Expressions[0]->ResolvedType.Kind == dbc::language::TypeKind::Integer);
    CHECK(Whole.Expressions[1]->Reference == dbc::language::ReferenceKind::BuiltinFunction);
    CHECK(Whole.Expressions[1]->ResolvedType.Kind == dbc::language::TypeKind::Real);

    const auto& Precise = Program.Statements[1];
    REQUIRE(Precise.Expressions.size() == 2);
    CHECK(Precise.Expressions[1]->Reference == dbc::language::ReferenceKind::BuiltinFunction);
    CHECK(Precise.Expressions[1]->ResolvedType.Kind == dbc::language::TypeKind::Integer);

    const auto& Text = Program.Statements[2];
    REQUIRE(Text.Expressions.size() == 2);
    CHECK(Text.Expressions[1]->Reference == dbc::language::ReferenceKind::BuiltinFunction);
    CHECK(Text.Expressions[1]->ResolvedType.Kind == dbc::language::TypeKind::String);
}

TEST_CASE("DBPro GLOBAL references inside functions reuse a compatible global declaration")
{
    const dbc::language::Program Compatible =
        dbc::language::Compile(Source("global shared = 999\n"
                                      "SetShared()\n"
                                      "function SetShared()\n"
                                      "  global shared as integer\n"
                                      "  shared = 42\n"
                                      "endfunction\n",
                                      dbc::language::LanguageProfile::DbPro, "global-reference.dba"));
    for (const auto& Diagnostic : Compatible.Diagnostics)
        INFO(dbc::language::FormatDiagnostic(*Compatible.Source, Diagnostic));
    CHECK_FALSE(Compatible.HasErrors());

    const dbc::language::Program Conflicting =
        dbc::language::Compile(Source("global shared as integer\n"
                                      "function SetShared()\n"
                                      "  global shared as float\n"
                                      "endfunction\n",
                                      dbc::language::LanguageProfile::DbPro, "global-conflict.dba"));
    CHECK(HasCode(Conflicting, "DBC2019"));
}

TEST_CASE("DBPro GLOBAL and LOCAL declare every name of a comma list")
{
    const dbc::language::Program Listed =
        dbc::language::Compile(Source("global a, b as integer, c# = 1.5\n"
                                      "function Work()\n"
                                      "  local d$, e as float\n"
                                      "endfunction\n",
                                      dbc::language::LanguageProfile::DbPro, "global-list.dba"));
    for (const auto& Diagnostic : Listed.Diagnostics)
        INFO(dbc::language::FormatDiagnostic(*Listed.Source, Diagnostic));
    CHECK_FALSE(Listed.HasErrors());
    REQUIRE(Listed.Statements.size() == 3);
    CHECK(Listed.Statements[0].Name == "A");
    CHECK(Listed.Statements[1].Name == "B");
    CHECK(Listed.Statements[1].HasExplicitType);
    CHECK(Listed.Statements[2].Name == "C#");
    CHECK(Listed.Statements[2].Expressions.size() == 1);

    const dbc::language::Program Empty =
        dbc::language::Compile(Source("global a,\n", dbc::language::LanguageProfile::DbPro, "global-empty-item.dba"));
    CHECK(HasCode(Empty, "DBC1209"));
}

TEST_CASE("Binder diagnoses profile availability and discontinuous arity")
{
    const dbc::language::Program Classic =
        dbc::language::Compile(Source("local x = 1\nposition camera 0,1,2,3\n", dbc::language::LanguageProfile::Dbc));
    CHECK(HasCode(Classic, "DBC2017"));
    CHECK(HasCode(Classic, "DBC2044"));

    const dbc::language::Program Professional = dbc::language::Compile(
        Source("position particles 1,2,3\n", dbc::language::LanguageProfile::DbPro, "arity.dba"));
    CHECK(HasCode(Professional, "DBC2044"));
}

TEST_CASE("Classic compatibility forms bind with corrected spellings and arities")
{
    const dbc::language::Program Program =
        dbc::language::Compile(Source("execute file \"tool\", \"--flag\", \".\"\n"
                                      "execute file \"tool\", \"--flag\", \".\", 1\n"
                                      "ftp get file \"remote.bin\", \"local.bin\"\n"
                                      "ftp get file \"remote.bin\", \"local.bin\", 1024\n"
                                      "save sound \"sample.wav\", 1\n"
                                      "print get static collision x()\n"
                                      "print listener angle x()\n"
                                      "texture$ = limb texture name$(1, 0)\n"
                                      "print appname$()\n"
                                      "print statistic(1)\n"
                                      "print animation looping(1)\n",
                                      dbc::language::LanguageProfile::Dbc, "classic-compat.dba"));
    for (const auto& Diagnostic : Program.Diagnostics)
        INFO(dbc::language::FormatDiagnostic(*Program.Source, Diagnostic));
    CHECK_FALSE(Program.HasErrors());
}

TEST_CASE("Classic accepts a bare zero-argument user function statement")
{
    const dbc::language::Program Program =
        dbc::language::Compile(Source("handle_explosion\n"
                                      "function handle_explosion()\n"
                                      "  print \"handled\"\n"
                                      "endfunction\n",
                                      dbc::language::LanguageProfile::Dbc, "bare-call.dba"));
    for (const auto& Diagnostic : Program.Diagnostics)
        INFO(dbc::language::FormatDiagnostic(*Program.Source, Diagnostic));
    REQUIRE_FALSE(Program.HasErrors());
    REQUIRE(Program.Statements.size() == 1);
    CHECK(Program.Statements.front().Kind == dbc::language::StatementKind::Expression);
    REQUIRE(Program.Statements.front().Expressions.size() == 1);
    CHECK(Program.Statements.front().Expressions.front()->Reference == dbc::language::ReferenceKind::UserFunction);
}

TEST_CASE("Professional does not inherit Classic bare user-function statement syntax")
{
    const dbc::language::Program Program =
        dbc::language::Compile(Source("handle_explosion\n"
                                      "function handle_explosion()\n"
                                      "endfunction\n",
                                      dbc::language::LanguageProfile::DbPro, "dbpro-bare-call.dba"));
    REQUIRE(Program.HasErrors());
    CHECK(HasCode(Program, "DBC2013"));
}

TEST_CASE("Free DBPro forms that do not run yet are explicitly unsupported")
{
    const dbc::language::Program Program = dbc::language::Compile(
        Source("phy make rigid body dynamic box 1\nphy end\n", dbc::language::LanguageProfile::DbPro,
               "dbpro-free-forms.dba"));
    CHECK(std::count_if(Program.Diagnostics.begin(), Program.Diagnostics.end(),
                        [](const auto& Diagnostic) { return Diagnostic.Code == "DBC2043"; }) == 2);
    CHECK(std::all_of(Program.Diagnostics.begin(), Program.Diagnostics.end(),
                      [](const auto& Diagnostic) { return Diagnostic.Code == "DBC2043"; }));
}

TEST_CASE("Forms referenced nowhere are unknown and carry no plugin diagnostic")
{
    for (const char* Text : {"multiplayer start\n", "bphys_ragdollbegin 1, 2.0\n", "make cloth 1\n",
                             "x# = max(1.0, 2.0)\n"})
    {
        CAPTURE(Text);
        const dbc::language::Program Program =
            dbc::language::Compile(Source(Text, dbc::language::LanguageProfile::DbPro, "dbpro-unreferenced.dba"));
        CHECK(Program.HasErrors());
        CHECK_FALSE(HasCode(Program, "DBC2043"));
        CHECK_FALSE(HasCode(Program, "DBC2049"));
    }
}

TEST_CASE("Forms of the removed plugins name their plugin")
{
    const auto Diagnosed = [](const char* Text)
    {
        const dbc::language::Program Program =
            dbc::language::Compile(Source(Text, dbc::language::LanguageProfile::DbPro, "dbpro-removed-physics.dba"));
        REQUIRE(HasCode(Program, "DBC2049"));
        return Program.Diagnostics.front().Message;
    };
    CHECK(Diagnosed("dyn start\n").find("Dark Dynamix") != std::string::npos);
    CHECK(Diagnosed("x = dyn get gravity x()\n").find("Dark Dynamix") != std::string::npos);
    CHECK(Diagnosed("build terrain 1\n").find("Advanced Terrain") != std::string::npos);
    CHECK(Diagnosed("h# = get terrain ground height(1, 2.0, 3.0)\n").find("use MAKE TERRAIN") != std::string::npos);
    CHECK(Diagnosed("lm start\n").find("DarkLIGHTS") != std::string::npos);
    CHECK(Diagnosed("lm start\n").find("; use") == std::string::npos);

    const dbc::language::Program Ode =
        dbc::language::Compile(Source("ode start\n", dbc::language::LanguageProfile::DbPro, "dbpro-ode.dba"));
    CHECK_FALSE(Ode.HasErrors());
}

TEST_CASE("Binder selects typed builtin overloads and rejects incompatible arguments")
{
    const dbc::language::Program Valid =
        dbc::language::Compile(Source("text 10, 20, \"hello\"\n"
                                      "value$ = left$(\"abc\", 2)\n"
                                      "read file 1, value\n"
                                      "read fileblock 1, \"payload.bin\"\n"
                                      "write fileblock 1, \"payload.bin\"\n",
                                      dbc::language::LanguageProfile::Dbc, "typed.dba"));
    CHECK_FALSE(Valid.HasErrors());

    const dbc::language::Program Invalid =
        dbc::language::Compile(Source("text 10, 20, 42\n"
                                      "value$ = left$(99, 2)\n"
                                      "read file 1, text$\n"
                                      "read fileblock 1, 99\n"
                                      "ftp get file 1, 2\n",
                                      dbc::language::LanguageProfile::Dbc, "typed.dba"));
    REQUIRE(Invalid.HasErrors());
    CHECK(HasCode(Invalid, "DBC2048"));
}

TEST_CASE("Includes inherit the immutable root profile")
{
    const dbc::language::Program Parsed =
        dbc::language::LexAndParse(Source("#include \"shared.dba\"\n", dbc::language::LanguageProfile::Dbc));
    REQUIRE_FALSE(Parsed.HasErrors());
    REQUIRE(Parsed.Includes.size() == 1);
    CHECK(Parsed.Includes.front().Path == "shared.dba");
    CHECK(Parsed.Includes.front().StatementIndex == 0);
    CHECK(dbc::language::IsLanguageSource("shared.DBA"));
    CHECK(dbc::language::IsLanguageSource("shared.dba"));
}

TEST_CASE("Includes are expanded at their directive and preserve source diagnostics")
{
    const auto Root = Source("before = 1\n#include \"shared.dba\"\nafter = Twice(before)\n",
                             dbc::language::LanguageProfile::Dbc, "project/main.dba");
    const dbc::language::IncludeLoader Loader =
        [](const dbc::language::SourceDocument&, const std::filesystem::path& Path, std::string&)
    {
        if (Path == "shared.dba")
            return Source("function Twice(value)\n  exitfunction value * 2\nendfunction\n",
                          dbc::language::LanguageProfile::Dbc, "project/shared.dba");
        return std::shared_ptr<const dbc::language::SourceDocument>{};
    };
    const dbc::language::Program Program = dbc::language::Compile(Root, {}, Loader);
    for (const dbc::language::Diagnostic& Diagnostic : Program.Diagnostics)
        INFO(dbc::language::FormatDiagnostic(*Program.Source, Diagnostic));
    CHECK_FALSE(Program.HasErrors());
    REQUIRE(Program.Functions.size() == 1);
    CHECK(Program.Functions.front().Span.LogicalPath == "project/shared.dba");
}

TEST_CASE("Includes reject profile changes and cycles")
{
    const dbc::language::IncludeLoader ProfileLoader =
        [](const dbc::language::SourceDocument&, const std::filesystem::path&, std::string&)
    { return Source("print 1\n", dbc::language::LanguageProfile::DbPro, "shared.dba"); };
    const dbc::language::Program CrossProfile = dbc::language::Compile(
        Source("#include \"shared.dba\"\n", dbc::language::LanguageProfile::Dbc, "main.dba"), {}, ProfileLoader);
    CHECK(HasCode(CrossProfile, "DBC1224"));

    const dbc::language::IncludeLoader CycleLoader =
        [](const dbc::language::SourceDocument&, const std::filesystem::path&, std::string&)
    { return Source("#include \"main.dba\"\n", dbc::language::LanguageProfile::Dbc, "main.dba"); };
    const dbc::language::Program Cycle = dbc::language::Compile(
        Source("#include \"main.dba\"\n", dbc::language::LanguageProfile::Dbc, "main.dba"), {}, CycleLoader);
    CHECK(HasCode(Cycle, "DBC1225"));
}

TEST_CASE("Deep include chains keep each profile's order on a 512 KB thread")
{
    constexpr std::size_t Depth = 400;
    std::map<std::filesystem::path, std::string> Sources;
    for (std::size_t Index = 1; Index <= Depth; ++Index)
    {
        std::string Text = "enter" + std::to_string(Index) + " = 1\n";
        if (Index < Depth)
            Text += "#include \"level" + std::to_string(Index + 1) + ".dba\"\n";
        Text += "leave" + std::to_string(Index) + " = 1\n";
        Sources.emplace("level" + std::to_string(Index) + ".dba", std::move(Text));
    }
    const dbc::language::IncludeLoader Loader =
        [&Sources](const dbc::language::SourceDocument& Including, const std::filesystem::path& Path, std::string&)
    {
        const auto Found = Sources.find(Path);
        if (Found == Sources.end())
            return std::shared_ptr<const dbc::language::SourceDocument>{};
        return Source(Found->second, Including.Profile, Path.string());
    };

    for (const auto Profile : {dbc::language::LanguageProfile::Dbc, dbc::language::LanguageProfile::DbPro})
    {
        dbc::language::Program Program;
        // macOS secondary threads use the same 512 KB stack as the Studio's export worker.
        std::thread(
            [&]
            {
                Program = dbc::language::Compile(Source("before = 0\n#include \"level1.dba\"\nmiddle = 0\n"
                                                        "#include \"level1.dba\"\nafter = 0\n",
                                                        Profile),
                                                 {}, Loader);
            })
            .join();
        for (const auto& Diagnostic : Program.Diagnostics)
            INFO(dbc::language::FormatDiagnostic(*Program.Source, Diagnostic));
        REQUIRE_FALSE(Program.HasErrors());
        REQUIRE(Program.Statements.size() == Depth * 4 + 3);
        CHECK(Program.Includes.size() == Depth * 2);
        CHECK(Program.Statements.front().Expressions.front()->Text == "BEFORE");
        const auto Name = [&Program](std::size_t Index) { return Program.Statements[Index].Expressions.front()->Text; };
        if (Profile == dbc::language::LanguageProfile::DbPro)
        {
            // DBPro appends each included file after the program, and a nested file after its parent.
            CHECK(Name(1) == "MIDDLE");
            CHECK(Name(2) == "AFTER");
            for (std::size_t Pass = 0; Pass < 2; ++Pass)
            {
                for (std::size_t Index = 1; Index <= Depth; ++Index)
                {
                    const std::size_t Enter = 3 + Pass * Depth * 2 + (Index - 1) * 2;
                    CHECK(Name(Enter) == "ENTER" + std::to_string(Index));
                    CHECK(Name(Enter + 1) == "LEAVE" + std::to_string(Index));
                }
            }
        }
        else
        {
            CHECK(Name(Depth * 2 + 1) == "MIDDLE");
            CHECK(Program.Statements.back().Expressions.front()->Text == "AFTER");
            for (std::size_t Pass = 0; Pass < 2; ++Pass)
            {
                const std::size_t Begin = Pass * (Depth * 2 + 1) + 1;
                for (std::size_t Index = 1; Index <= Depth; ++Index)
                {
                    CHECK(Name(Begin + Index - 1) == "ENTER" + std::to_string(Index));
                    CHECK(Name(Begin + Depth * 2 - Index) == "LEAVE" + std::to_string(Index));
                }
            }
        }
        const dbc::vm::CompileResult Lowered = dbc::vm::Lower(Program);
        REQUIRE(Lowered.Success());
        CHECK(dbc::vm::Verify(*Lowered.Bytecode).Success());
    }
}

TEST_CASE("AS declarations are not accepted by the Classic profile")
{
    const dbc::language::Program Classic =
        dbc::language::Compile(Source("dim values(3) as integer\n", dbc::language::LanguageProfile::Dbc));
    CHECK(HasCode(Classic, "DBC2046"));
}

TEST_CASE("Diagnostics are deterministic and source positioned")
{
    const auto Document = Source("print missing(1)\n", dbc::language::LanguageProfile::Dbc);
    const dbc::language::Program First = dbc::language::Compile(Document);
    const dbc::language::Program Second = dbc::language::Compile(Document);
    REQUIRE(First.Diagnostics.size() == Second.Diagnostics.size());
    REQUIRE_FALSE(First.Diagnostics.empty());
    for (std::size_t Index = 0; Index < First.Diagnostics.size(); ++Index)
    {
        CHECK(First.Diagnostics[Index].Code == Second.Diagnostics[Index].Code);
        CHECK(First.Diagnostics[Index].Message == Second.Diagnostics[Index].Message);
        CHECK(First.Diagnostics[Index].Span.Begin.Offset == Second.Diagnostics[Index].Span.Begin.Offset);
    }
    CHECK(First.Diagnostics.front().Span.Begin.Line == 1);
}

TEST_CASE("Labels are scoped to their entry block or function")
{
    const dbc::language::Program CrossScope = dbc::language::Compile(Source("function Jump()\n"
                                                                            "  goto outside\n"
                                                                            "endfunction\n"
                                                                            "outside:\n",
                                                                            dbc::language::LanguageProfile::Dbc));
    CHECK(HasCode(CrossScope, "DBC2010"));

    const dbc::language::Program LocalDuplicates = dbc::language::Compile(Source("function First()\n"
                                                                                 "again:\n"
                                                                                 "  exitfunction 1\n"
                                                                                 "endfunction\n"
                                                                                 "function Second()\n"
                                                                                 "again:\n"
                                                                                 "  exitfunction 2\n"
                                                                                 "endfunction\n",
                                                                                 dbc::language::LanguageProfile::Dbc));
    CHECK_FALSE(HasCode(LocalDuplicates, "DBC2006"));
}

TEST_CASE("The new parser accepts every BASIC regression source")
{
    const std::filesystem::path Root = std::filesystem::path(TEST_SOURCE_DIR) / "tests" / "dba";
    std::map<std::string, dbc::language::LanguageProfile> Profiles;
    {
        std::ifstream Input(Root / "test_profiles.tsv");
        for (std::string Line; std::getline(Input, Line);)
        {
            if (Line.empty() || Line.front() == '#')
                continue;
            const std::size_t Separator = Line.find('\t');
            REQUIRE(Separator != std::string::npos);
            Profiles.emplace(Line.substr(0, Separator), Line.substr(Separator + 1) == "dbc"
                                                            ? dbc::language::LanguageProfile::Dbc
                                                            : dbc::language::LanguageProfile::DbPro);
        }
    }
    std::size_t Parsed = 0;
    std::size_t Goldens = 0;
    for (const std::filesystem::directory_entry& Entry : std::filesystem::directory_iterator(Root))
    {
        if (Entry.is_regular_file() && Entry.path().extension() == ".expected")
        {
            ++Goldens;
        }
        if (!Entry.is_regular_file() || !dbc::language::IsLanguageSource(Entry.path()) ||
            Entry.path().stem().string().rfind("test_", 0) != 0)
        {
            continue;
        }
        const auto Profile = Profiles.find(Entry.path().filename().string());
        REQUIRE(Profile != Profiles.end());
        const auto Document = std::make_shared<const dbc::language::SourceDocument>(
            dbc::language::SourceDocument{Entry.path(), ReadAll(Entry.path()), Profile->second});
        const dbc::language::Program Program = dbc::language::LexAndParse(Document);
        std::string Details = Entry.path().string();
        for (const auto& Diagnostic : Program.Diagnostics)
        {
            Details += "\n" + dbc::language::FormatDiagnostic(*Document, Diagnostic);
        }
        INFO(Details);
        CHECK_FALSE(Program.HasErrors());
        ++Parsed;
    }
    // Every golden has a source and every source is parsed: nothing is silently skipped.
    CHECK(Goldens > 0);
    CHECK(Parsed == Goldens);
}

namespace
{
    // Resolves #INCLUDE against the including file's directory, as the execution service does.
    std::shared_ptr<const dbc::language::SourceDocument> LoadIncludeFromDisk(
        const dbc::language::SourceDocument& Including, const std::filesystem::path& Include, std::string& Error)
    {
        const std::filesystem::path Path =
            Include.is_absolute() ? Include : Including.LogicalPath.parent_path() / Include;
        if (!dbc::language::IsLanguageSource(Path))
        {
            Error = "#INCLUDE must reference a .dba source: " + Path.string();
            return {};
        }
        if (!std::filesystem::is_regular_file(Path))
        {
            Error = "#INCLUDE not found: " + Path.string();
            return {};
        }
        return std::make_shared<const dbc::language::SourceDocument>(
            dbc::language::SourceDocument{Path, ReadAll(Path), Including.Profile});
    }

    struct CorpusExpectation
    {
        std::string Profile;
        std::string Stage;
        std::string Codes;

        bool operator==(const CorpusExpectation&) const = default;
    };

    std::map<std::string, CorpusExpectation> ReadCorpusExpectations(const std::filesystem::path& Path)
    {
        std::map<std::string, CorpusExpectation> Result;
        std::ifstream Input(Path);
        for (std::string Line; std::getline(Input, Line);)
        {
            if (Line.empty() || Line.front() == '#')
                continue;
            const std::size_t First = Line.find('|');
            const std::size_t Second = Line.find('|', First + 1);
            const std::size_t Third = Line.find('|', Second + 1);
            REQUIRE(First != std::string::npos);
            REQUIRE(Second != std::string::npos);
            REQUIRE(Third != std::string::npos);
            Result.emplace(Line.substr(0, First),
                           CorpusExpectation{Line.substr(First + 1, Second - First - 1),
                                             Line.substr(Second + 1, Third - Second - 1), Line.substr(Third + 1)});
        }
        return Result;
    }

    int StageRank(std::string_view Code)
    {
        const int Number = std::stoi(std::string(Code.substr(3)));
        if (Number < 1100)
            return 0;
        if (Number < 2000)
            return 1;
        if (Number < 3000)
            return 2;
        if (Number < 4000)
            return 3;
        return 4;
    }

    CorpusExpectation FailureExpectation(std::string Profile, const std::vector<dbc::language::Diagnostic>& Diagnostics)
    {
        int Rank = 5;
        std::vector<std::string> Codes;
        for (const auto& Diagnostic : Diagnostics)
        {
            if (Diagnostic.Severity != dbc::language::DiagnosticSeverity::Error)
                continue;
            const int Candidate = StageRank(Diagnostic.Code);
            if (Candidate < Rank)
            {
                Rank = Candidate;
                Codes.clear();
            }
            if (Candidate == Rank)
                Codes.push_back(Diagnostic.Code);
        }
        std::sort(Codes.begin(), Codes.end());
        Codes.erase(std::unique(Codes.begin(), Codes.end()), Codes.end());
        std::string Joined;
        for (const std::string& Code : Codes)
        {
            if (!Joined.empty())
                Joined += ',';
            Joined += Code;
        }
        static constexpr std::string_view Stages[] = {"lex", "parse", "bind", "lower", "verify"};
        return {std::move(Profile), Rank < 5 ? std::string(Stages[Rank]) : std::string("verify"), std::move(Joined)};
    }
} // namespace

TEST_CASE("Every example has an exact parse bind lower and verify expectation")
{
    const std::filesystem::path Examples = std::filesystem::path(TEST_SOURCE_DIR) / "examples";
    const std::filesystem::path ExpectationsPath =
        std::filesystem::path(TEST_SOURCE_DIR) / "tests" / "unit" / "corpus_expectations.txt";
    const auto Expected = ReadCorpusExpectations(ExpectationsPath);
    REQUIRE_FALSE(Expected.empty());

    std::map<std::string, CorpusExpectation> Actual;
    std::size_t Verified = 0;
    for (const char* Root : {"dbc", "dbpro", "open-dbc"})
    {
        for (const std::filesystem::directory_entry& Entry :
             std::filesystem::recursive_directory_iterator(Examples / Root))
        {
            if (!Entry.is_regular_file() || !dbc::language::IsLanguageSource(Entry.path()))
                continue;
            const std::string Key = std::filesystem::relative(Entry.path(), Examples).generic_string();
            const auto ExpectedEntry = Expected.find(Key);
            REQUIRE(ExpectedEntry != Expected.end());
            const std::string Profile = ExpectedEntry->second.Profile;
            const dbc::language::LanguageProfile LanguageProfile =
                Profile == "dbc" ? dbc::language::LanguageProfile::Dbc : dbc::language::LanguageProfile::DbPro;
            const auto Document = std::make_shared<const dbc::language::SourceDocument>(
                dbc::language::SourceDocument{Entry.path(), ReadAll(Entry.path()), LanguageProfile});
            const dbc::language::Program Program =
                dbc::language::Compile(Document, {.RejectUnsupported = true}, LoadIncludeFromDisk);
            if (Program.HasErrors())
            {
                Actual.emplace(Key, FailureExpectation(Profile, Program.Diagnostics));
                continue;
            }
            const dbc::vm::CompileResult Lowered = dbc::vm::Lower(Program);
            if (!Lowered.Success())
            {
                Actual.emplace(Key, FailureExpectation(Profile, Lowered.Diagnostics));
                continue;
            }
            const dbc::vm::VerificationResult VerifiedProgram = dbc::vm::Verify(*Lowered.Bytecode);
            if (!VerifiedProgram.Success())
            {
                Actual.emplace(Key, FailureExpectation(Profile, VerifiedProgram.Diagnostics));
                continue;
            }
            Actual.emplace(Key, CorpusExpectation{Profile, "verified", "-"});
            ++Verified;
        }
    }

    std::string Report = "verified corpus: " + std::to_string(Verified) + " / " + std::to_string(Actual.size());
    for (const auto& [Path, ExpectedValue] : Expected)
    {
        const auto Found = Actual.find(Path);
        if (Found == Actual.end())
            Report += "\nMISSING " + Path;
        else if (!(Found->second == ExpectedValue))
            Report += "\nCHANGED " + Path + " expected " + ExpectedValue.Stage + "/" + ExpectedValue.Codes +
                      " actual " + Found->second.Stage + "/" + Found->second.Codes;
    }
    for (const auto& [Path, UnusedId] : Actual)
        if (!Expected.contains(Path))
            Report += "\nUNRECORDED " + Path;
    INFO(Report);
    CHECK(Actual == Expected);
}

TEST_CASE("The typed parser accepts every tracked BASIC example")
{
    const std::filesystem::path Examples = std::filesystem::path(TEST_SOURCE_DIR) / "examples";
    const auto Expected =
        ReadCorpusExpectations(std::filesystem::path(TEST_SOURCE_DIR) / "tests" / "unit" / "corpus_expectations.txt");
    const std::vector<std::filesystem::path> Roots = {
        Examples / "dbc",
        Examples / "dbpro",
        Examples / "open-dbc",
    };
    std::size_t Parsed = 0;
    for (const std::filesystem::path& Root : Roots)
    {
        for (const std::filesystem::directory_entry& Entry : std::filesystem::recursive_directory_iterator(Root))
        {
            if (!Entry.is_regular_file() || !dbc::language::IsLanguageSource(Entry.path()))
            {
                continue;
            }
            const std::string Key = std::filesystem::relative(Entry.path(), Examples).generic_string();
            const auto ExpectedEntry = Expected.find(Key);
            REQUIRE(ExpectedEntry != Expected.end());
            const dbc::language::LanguageProfile Profile = ExpectedEntry->second.Profile == "dbc"
                                                               ? dbc::language::LanguageProfile::Dbc
                                                               : dbc::language::LanguageProfile::DbPro;
            const auto Document = std::make_shared<const dbc::language::SourceDocument>(
                dbc::language::SourceDocument{Entry.path(), ReadAll(Entry.path()), Profile});
            const dbc::language::Program Program = dbc::language::LexAndParse(Document);
            std::string Details = Entry.path().string();
            for (const auto& Diagnostic : Program.Diagnostics)
            {
                Details += "\n" + dbc::language::FormatDiagnostic(*Document, Diagnostic) + " [" +
                           std::string(dbc::language::Lexeme(*Document, Diagnostic.Span)) + "]";
            }
            const bool UsesDbProPointerDereference = Entry.path().filename() == "basic2d1.dba";
            if (UsesDbProPointerDereference)
            {
                // `col = *workptr` is the DBPro pointer dereference, which stays unsupported.
                INFO(Details);
                CHECK(Program.HasErrors());
                for (const auto& Diagnostic : Program.Diagnostics)
                    CHECK(Diagnostic.Code == "DBC1110");
            }
            else
            {
                INFO(Details);
                CHECK_FALSE(Program.HasErrors());
            }
            ++Parsed;
        }
    }
    CHECK(Parsed == Expected.size());
}

TEST_CASE("A line of many words parses in linear time")
{
    // Searching every prefix for a command's name took minutes on a line this long.
    const dbc::language::Program Program =
        dbc::language::Compile(Source(Repeat("alpha ", 200000) + "\n", dbc::language::LanguageProfile::DbPro));
    CHECK(Program.HasErrors());
    const dbc::language::Program Command = dbc::language::Compile(
        Source("set camera to follow 1, 2, 3, 4, 5, 6, 7, 0\n", dbc::language::LanguageProfile::DbPro));
    CHECK_FALSE(Command.HasErrors());
}

TEST_CASE("Blocks and expressions nest up to the limit on a 512 KB thread")
{
    const std::vector<std::string> Programs = NestedPrograms(dbc::language::KMaxNestingDepth);
    const std::vector<NestedBuild> Results = BuildOnSecondaryThread(Programs);
    REQUIRE(Results.size() == Programs.size());
    for (std::size_t Index = 0; Index < Results.size(); ++Index)
    {
        INFO("shape " << Index);
        CHECK(Results[Index].Codes.empty());
        CHECK(Results[Index].Lowered);
    }
}

TEST_CASE("Nesting past the limit reports one diagnostic and parses what follows")
{
    const std::vector<std::string> Programs = NestedPrograms(dbc::language::KMaxNestingDepth + 1);
    const std::vector<std::string> Expected = {"DBC1107", "DBC1107", "DBC1107", "DBC1107",
                                               "DBC1226", "DBC1226", "DBC1107"};
    REQUIRE(Programs.size() == Expected.size());
    const std::vector<NestedBuild> Results = BuildOnSecondaryThread(Programs);
    REQUIRE(Results.size() == Programs.size());
    for (std::size_t Index = 0; Index < Results.size(); ++Index)
    {
        INFO("shape " << Index);
        CHECK(Results[Index].Codes == std::vector<std::string>{Expected[Index]});
    }

    const std::string Members = "x = a" + Repeat(".b", dbc::language::KMaxNestingDepth + 1) + "\n";
    const dbc::language::Program Program =
        dbc::language::LexAndParse(Source(Members, dbc::language::LanguageProfile::DbPro));
    REQUIRE(Program.Diagnostics.size() == 1);
    CHECK(Program.Diagnostics.front().Code == "DBC1107");
}

TEST_CASE("Numeric literals must fit 64-bit integers and finite doubles")
{
    const std::vector<std::string> Rejected = {
        "x = 9223372036854775808\n",       "x = 0x8000000000000000\n", "x = 0x10000000000000000\n",
        "x = %1" + Repeat("0", 63) + "\n", "x# = 1.0e999\n",
    };
    for (const std::string& Text : Rejected)
    {
        INFO(Text);
        const dbc::language::Program Program =
            dbc::language::Compile(Source(Text, dbc::language::LanguageProfile::DbPro));
        REQUIRE(Program.Diagnostics.size() == 1);
        CHECK(Program.Diagnostics.front().Code == "DBC1108");
    }
    const std::vector<std::string> Accepted = {
        "x = 9223372036854775807\n",
        "x = -9223372036854775807\n",
        "x = 0xFFFFFFFF\n",
        "x = %1" + Repeat("1", 62) + "\n",
        "x# = 1.5e308\n",
    };
    for (const std::string& Text : Accepted)
    {
        INFO(Text);
        CHECK_FALSE(dbc::language::Compile(Source(Text, dbc::language::LanguageProfile::DbPro)).HasErrors());
    }
}

TEST_CASE("A leading UTF-8 byte order mark is skipped")
{
    const auto Document = Source("\xEF\xBB\xBFprint 1\n", dbc::language::LanguageProfile::Dbc);
    const dbc::language::Program Program = dbc::language::Compile(Document);
    CHECK_FALSE(Program.HasErrors());
    REQUIRE_FALSE(Program.Tokens.empty());
    CHECK(dbc::language::Lexeme(*Document, Program.Tokens.front().Span) == "print");
}

TEST_CASE("An expression that ends early is reported at its last token")
{
    const dbc::language::Program Program =
        dbc::language::Compile(Source("print 1\nx = 2 +\n", dbc::language::LanguageProfile::Dbc));
    REQUIRE(HasCode(Program, "DBC1103"));
    for (const auto& Diagnostic : Program.Diagnostics)
    {
        if (Diagnostic.Code != "DBC1103")
            continue;
        CHECK(Diagnostic.Span.Begin.Line == 2);
        CHECK(Diagnostic.Span.Begin.Column == 7);
    }
}

TEST_CASE("DBPro bare AS declarations inside FUNCTION are local and inline TYPE parses multi-word types")
{
    const dbc::language::Program Program = dbc::language::Compile(Source(
        "type Vec2 x as float y as float endtype\n"
        "type Wide a as double integer b as double float c as integer endtype\n"
        "p as Vec2\n"
        "p.x = 1.0\n"
        "w as Wide\n"
        "w.a = 5000000000\n"
        "w.b = 3.25\n"
        "w.c = 7\n"
        "r# = MakeScalar()\n"
        "q as Vec2\n"
        "q = MakeVec()\n"
        "end\n"
        "function MakeScalar()\n"
        "  v as float = 1.5\n"
        "  exitfunction v\n"
        "endfunction 0.0\n"
        "function MakeVec()\n"
        "  p as Vec2\n"
        "  p.x = 4.5\n"
        "  p.y = 9.0\n"
        "endfunction p\n",
        dbc::language::LanguageProfile::DbPro, "dbpro-bare-as-and-inline-type.dba"));
    for (const dbc::language::Diagnostic& Diagnostic : Program.Diagnostics)
        INFO(dbc::language::FormatDiagnostic(*Program.Source, Diagnostic));
    REQUIRE_FALSE(Program.HasErrors());
    REQUIRE(Program.Types.size() == 2);
    REQUIRE(Program.Types[1].Fields.size() == 3);
    CHECK(Program.Types[1].Fields[0].Name == "A");
    CHECK(Program.Types[1].Fields[0].DeclaredType.Kind == dbc::language::TypeKind::Integer);
    CHECK(Program.Types[1].Fields[0].DeclaredType.Width == dbc::language::IntegerWidth::Int64);
    CHECK(Program.Types[1].Fields[1].Name == "B");
    CHECK(Program.Types[1].Fields[1].DeclaredType.Kind == dbc::language::TypeKind::Real);
    CHECK(Program.Types[1].Fields[2].Name == "C");
    CHECK(Program.Types[1].Fields[2].DeclaredType.Kind == dbc::language::TypeKind::Integer);
    REQUIRE(Program.Functions.size() == 2);
    CHECK(Program.Functions[0].ReturnType.Kind == dbc::language::TypeKind::Real);
    CHECK(Program.Functions[1].ReturnType.Kind == dbc::language::TypeKind::UserDefined);
    CHECK(Program.Functions[1].ReturnType.Name == "VEC2");

    // Classic still rejects bare AS inside FUNCTION with DBC2046 only (no spurious DBC2017).
    const dbc::language::Program Classic = dbc::language::Compile(Source("function Bad()\n"
                                                                         "  v as float\n"
                                                                         "endfunction\n",
                                                                         dbc::language::LanguageProfile::Dbc));
    CHECK(HasCode(Classic, "DBC2046"));
    CHECK_FALSE(HasCode(Classic, "DBC2017"));
}
