// Tries the files this library and the hook talk through (dll/gp_hook_calls.h), with the hook's part played here.
#include "../../dll/gp_hook_calls.h"
#undef NDEBUG
#include <cassert>

int main(int, char **argv)
{
    const std::string dir = argv[1];
    gp_hook::Calls calls;
    calls.use(dir);

    gp_hook::Fields fields;
    fields.add("url", "https://example.org/?a=1&b=2");
    fields.add("header", std::string("X\nline\tone\0two", 14));
    fields.add("header", "second");
    fields.add("size", -5LL);
    fields.add("empty", "");
    const gp_hook::Fields same = gp_hook::Fields::parse(fields.text());
    assert(same.get("url") == fields.get("url"));
    assert(same.every("header") == fields.every("header") && same.every("header").size() == 2 && same.every("header")[0].size() == 14);
    assert(same.number("size") == -5 && same.number("absent", 7) == 7 && same.get("empty", "x").empty() && same.get("absent", "x") == "x");
    // What is not of the format is left out, and nothing is read past the end.
    assert(gp_hook::Fields::parse("no tab\nodd\t123\nbad\tzz\n\nok\t41").every("ok")[0] == "A");
    assert(gp_hook::Fields::parse("odd\t123").get("odd", "none") == "none");

    // Nobody listens, or the one who does is another process: nothing is asked.
    assert(!calls.available() && calls.ask("http", fields).empty());
    const std::string other = std::to_string((long)getpid() + 1), own = std::to_string((long)getpid());
    assert(gp_hook::write_file(dir + "/hook.ready", other.data(), other.size()) && !calls.available());
    assert(gp_hook::write_file(dir + "/hook.ready", own.data(), own.size()) && calls.available());

    const std::string body("a\0b", 3);
    const std::string id = calls.ask("http", fields, &body);
    assert(!id.empty() && !calls.taken(id));
    gp_hook::Fields asked;
    assert(calls.answer(id, "request", asked) && asked.get("kind") == "http" && asked.number("body") == 3 && asked.get("url") == fields.get("url"));
    std::string sent;
    assert(gp_hook::read_file(calls.path(id, "body"), sent) && sent == body);
    unlink(calls.path(id, "request").c_str());
    assert(calls.taken(id));

    gp_hook::Fields got;
    assert(!calls.answer(id, "done", got) && calls.content_size(id) == 0);
    gp_hook::write_file(calls.path(id, "data"), "0123456789", 10);
    char part[4] = {0};
    assert(calls.content_size(id) == 10 && calls.content(id, 6, part, 4) && !memcmp(part, "6789", 4));
    assert(!calls.content(id, 8, part, 4) && calls.content(id, 10, part, 0));

    // Not wanted any more while the hook works: it is told. Once done, or never read, everything is simply cleared.
    calls.cancel(id);
    assert(gp_hook::exists(calls.path(id, "cancel")));
    unlink(calls.path(id, "cancel").c_str());
    gp_hook::write_file(calls.path(id, "done"), "", 0);
    calls.cancel(id);
    assert(!gp_hook::exists(calls.path(id, "cancel")) && !gp_hook::exists(calls.path(id, "data")) && !gp_hook::exists(calls.path(id, "done")));
    const std::string never = calls.ask("http", fields, &body);
    assert(never != id);
    calls.cancel(never);
    assert(!gp_hook::exists(calls.path(never, "cancel")) && !gp_hook::exists(calls.path(never, "body")) && !gp_hook::exists(calls.path(never, "request")));
    puts("hook calls: ok");
}
