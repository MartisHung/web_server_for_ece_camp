const std = @import("std");
const Io = std.Io;
const http = std.http;

const shared_dir = "shared_files";
const port = 8080;

// Locale handed to the child `tree` when rendering /tree listings, so entries
// sort the same way they do in the operator's own terminal (std.process.run does
// not forward the parent environment). Change this if your shell uses a different
// locale; an unavailable locale degrades gracefully to C/byte ordering.
const tree_locale = "en_US.UTF-8";

// Where snoopers get sent when they probe for secrets.
const trap_redirect = "https://www.youtube.com/watch?app=desktop&v=6omHDfHITZ4";

// GET /repo -> the Day 2 GitHub repository (only Day 2 has one).
const repo_redirect = "https://github.com/MartisHung/camp_of_ece_day_two";

// GET /native-exe/{64,32} -> this server's own Windows builds, served from the
// working directory. Unlisted: they appear nowhere client-facing (/files, links);
// only someone told the URL can fetch them.
const exe_file_64 = "main.exe"; // x86_64 Windows build
const exe_file_32 = "main32.exe"; // x86 (32-bit) Windows build

// GET /dep -> Day 2's offline dependency bundle (the libraries pulled out of
// Day2.source), for students who can't reach the internet. Day-2 only, and NOT
// gated by the answer switch — it's always downloadable on Day 2.
const dep_file = "dep-libs.zip";

// Any request whose path contains one of these (case-insensitive) is treated as
// a scanner sniffing for secrets and bounced to `trap_redirect`. (Note: "answer"
// is NOT here — answer files are a real, gated resource, see `expose_answer`.)
const trap_needles = [_][]const u8{
    ".env",
    "passwd",
    "password",
    ".zsh_history",
    ".bash_history",
    ".ssh",
    "id_rsa",
    ".git",
    ".aws",
    "wp-config",
    ".npmrc",
    ".htpasswd",
    ".zshrc",
};
// Maximum number of clients served simultaneously. Downloads are I/O-bound
// (each handler spends its time blocked on the network, ~0 CPU), so this can be
// well above the core count without eating CPU — it mostly needs to exceed the
// number of clients pulling large files at once, or they queue up and time out.
const max_connections = 64;
// How many connections the kernel will queue while all slots are busy. A big
// backlog means bursts wait instead of being refused.
const kernel_backlog = 1024;

// The archive files don't change during a run, so each bundle's `tree`-style
// listing is rendered once at startup: written to `shared_files/<base>.tree` (so
// it's a real, viewable file too) and cached here for the /tree route — no
// per-request work, no CPU cost when a client hits /tree.
const TreeDoc = struct { name: []const u8, text: []const u8 };
var tree_docs: [64]TreeDoc = undefined;
var tree_docs_len: usize = 0;

// Set once at startup from stdin. `today_day` filters which DayN.* files the
// listing shows; `expose_answer` gates DayN.answer.* downloads (off -> trap).
var today_day_buf: [64]u8 = undefined;
var today_day: []const u8 = "";
var expose_answer: bool = false;

pub fn main() !void {
    var threaded: Io.Threaded = .init(std.heap.page_allocator, .{});
    defer threaded.deinit();
    const io = threaded.io();

    // Ask which day this run serves and whether answers are handed out.
    today_day = ask(io, "Which day is this run for? (e.g. 1): ", &today_day_buf);
    var ans_buf: [16]u8 = undefined;
    const ans = ask(io, "Expose answers for download? (y/N): ", &ans_buf);
    expose_answer = ans.len > 0 and (ans[0] == 'y' or ans[0] == 'Y');

    // Pre-render every archive's tree listing once (files are static per run).
    buildTreeDocs(io);

    const address = try Io.net.IpAddress.parse("0.0.0.0", port);
    var listener = try address.listen(io, .{ .reuse_address = true, .kernel_backlog = kernel_backlog });
    defer listener.deinit(io);

    std.debug.print("\nListening on 0.0.0.0:{d} (up to {d} concurrent clients)\n", .{ port, max_connections });
    std.debug.print("  Day = {s}   answer = {s}\n", .{ today_day, if (expose_answer) "OPEN" else "LOCKED (-> trap)" });
    std.debug.print("  GET /                -> redirect to /files\n", .{});
    std.debug.print("  GET /health          -> ok\n", .{});
    std.debug.print("  GET /files           -> list this day's bundles\n", .{});
    std.debug.print("  GET /files/<name>    -> download raw bundle\n", .{});
    std.debug.print("  GET /tree/<name>     -> list archive contents\n", .{});
    std.debug.print("  GET /native-exe/{{64,32}} -> (unlisted) Windows build (x86_64 / x86)\n", .{});

    // Accept connections on the main thread and hand each one to its own
    // concurrent handler. `slots` bounds the number of in-flight connections to
    // `max_connections`: a permit is taken before accepting and released when
    // the handler finishes, so at most `max_connections` clients run at once and
    // no thread is held while the server is idle. Completed handler tasks free
    // themselves, so spawning per connection does not leak.
    var slots: Io.Semaphore = .{ .permits = max_connections };
    var group: Io.Group = .init;
    defer group.cancel(io);

    while (true) {
        slots.wait(io) catch break;
        const stream = listener.accept(io) catch |err| {
            std.debug.print("accept failed: {t}\n", .{err});
            slots.post(io);
            continue;
        };
        // Guarantee a real handler thread; only fall back to serving inline if
        // the runtime cannot spawn one (e.g. out of memory).
        group.concurrent(io, handleConnection, .{ io, stream, &slots }) catch {
            handleConnection(io, stream, &slots);
        };
    }
}

fn handleConnection(io: Io, stream: Io.net.Stream, slots: *Io.Semaphore) void {
    // Release the connection slot only after the socket is closed (defers run
    // LIFO), so a freed permit always means a fully released connection.
    defer slots.post(io);
    defer stream.close(io);
    var recv_buf: [8192]u8 = undefined;
    var send_buf: [8192]u8 = undefined;
    var stream_reader = stream.reader(io, &recv_buf);
    var stream_writer = stream.writer(io, &send_buf);
    var server = http.Server.init(&stream_reader.interface, &stream_writer.interface);
    const peer = stream.socket.address;

    // Serve requests on this connection until the client disconnects.
    while (true) {
        var request = server.receiveHead() catch return;
        // "IP:port -> METHOD /route" on arrival ...
        std.debug.print("{f} -> {t} {s}\n", .{ peer, request.head.method, request.head.target });
        handleRequest(io, &request) catch |err| {
            std.debug.print("{f} !! {t} ({t})\n", .{ peer, request.head.method, err });
            return;
        };
        // ... "IP:port <- METHOD /route" once the response is fully sent.
        std.debug.print("{f} <- {t} {s}\n", .{ peer, request.head.method, request.head.target });
    }
}

// Read one line from stdin (up to a newline), trimmed. Reads byte-by-byte so it
// behaves the same whether typed interactively or piped in.
fn ask(io: Io, prompt: []const u8, buf: []u8) []const u8 {
    std.debug.print("{s}", .{prompt});
    const stdin = Io.File.stdin();
    var i: usize = 0;
    while (i < buf.len) {
        var ch: [1]u8 = undefined;
        const n = stdin.readStreaming(io, &.{&ch}) catch break;
        if (n == 0 or ch[0] == '\n') break;
        buf[i] = ch[0];
        i += 1;
    }
    return std.mem.trim(u8, buf[0..i], " \t\r");
}

fn redirectToTrap(request: *http.Server.Request) !void {
    try request.respond("", .{
        .status = .found,
        .extra_headers = &.{.{ .name = "location", .value = trap_redirect }},
    });
}

fn handleRequest(io: Io, request: *http.Server.Request) !void {
    const target = request.head.target;

    // Strip the query string; routing only cares about the path.
    const path = if (std.mem.indexOfScalar(u8, target, '?')) |q| target[0..q] else target;

    // Scanner trap: anyone sniffing for secrets gets bounced elsewhere.
    if (isSensitiveProbe(path)) {
        std.debug.print("  trap: sniffing '{s}' -> redirect\n", .{path});
        try redirectToTrap(request);
        return;
    }

    // Tarballs are no longer served (students are all on Windows -> .zip only).
    // Any *.tar.* request just 404s.
    if (std.mem.indexOf(u8, path, ".tar") != null) {
        try request.respond("not found\n", .{ .status = .not_found });
        return;
    }

    if (std.mem.eql(u8, path, "/")) {
        try request.respond("", .{
            .status = .see_other,
            .extra_headers = &.{.{ .name = "location", .value = "/files" }},
        });
    } else if (std.mem.eql(u8, path, "/health") or std.mem.eql(u8, path, "/helth")) {
        try request.respond("ok\n", .{
            .extra_headers = &.{.{ .name = "content-type", .value = "text/plain" }},
        });
    } else if (std.mem.eql(u8, path, "/repo")) {
        // Only Day 2 has a repo; other days have none, so /repo simply 404s.
        if (std.mem.eql(u8, today_day, "2")) {
            try request.respond("", .{
                .status = .found,
                .extra_headers = &.{.{ .name = "location", .value = repo_redirect }},
            });
        } else {
            try request.respond("not found\n", .{ .status = .not_found });
        }
    } else if (std.mem.eql(u8, path, "/dep")) {
        // Only Day 2 ships an offline library bundle; not answer-gated.
        if (std.mem.eql(u8, today_day, "2")) {
            try serveRaw(io, request, dep_file);
        } else {
            try request.respond("not found\n", .{ .status = .not_found });
        }
    } else if (std.mem.eql(u8, path, "/native-exe/64")) {
        try serveExe(io, request, exe_file_64);
    } else if (std.mem.eql(u8, path, "/native-exe/32")) {
        try serveExe(io, request, exe_file_32);
    } else if (std.mem.eql(u8, path, "/files") or std.mem.eql(u8, path, "/files/")) {
        try listFiles(io, request);
    } else if (stripPrefix(path, "/files/")) |name| {
        try serveRaw(io, request, name);
    } else if (stripPrefix(path, "/tree/")) |name| {
        try serveTree(request, name);
    } else {
        try request.respond("not found\n", .{ .status = .not_found });
    }
}

fn stripPrefix(s: []const u8, prefix: []const u8) ?[]const u8 {
    return if (std.mem.startsWith(u8, s, prefix)) s[prefix.len..] else null;
}

fn isSensitiveProbe(target: []const u8) bool {
    for (trap_needles) |needle| {
        if (std.ascii.indexOfIgnoreCase(target, needle) != null) return true;
    }
    return false;
}

// An answer bundle (DayN.answer.*). These are only served when `expose_answer`.
fn isAnswerFile(name: []const u8) bool {
    return std.ascii.indexOfIgnoreCase(name, "answer") != null;
}

fn existsIn(dir: *Io.Dir, io: Io, name: []const u8) bool {
    const f = dir.openFile(io, name, .{}) catch return false;
    f.close(io);
    return true;
}

fn fileSize(dir: *Io.Dir, io: Io, name: []const u8) u64 {
    const f = dir.openFile(io, name, .{}) catch return 0;
    defer f.close(io);
    return f.length(io) catch 0;
}

fn isZip(name: []const u8) bool {
    return std.mem.endsWith(u8, name, ".zip");
}

// Render one category (Source / Answer) as a bullet with the <base>.zip download
// link and a "列出內容" link. Returns false if the zip doesn't exist.
fn emitCategory(w: *Io.Writer, dir: *Io.Dir, io: Io, label: []const u8, base: []const u8) !bool {
    var name_buf: [192]u8 = undefined;
    const nm = std.fmt.bufPrint(&name_buf, "{s}.zip", .{base}) catch return false;
    if (!existsIn(dir, io, nm)) return false;

    const size = fileSize(dir, io, nm);
    try w.print("<li><div class=\"cat\">{s}</div>\n", .{label});
    try w.print("<div class=\"f\"><span class=\"n\">{s}</span><span class=\"sz\">{Bi:.1}</span>", .{ nm, size });
    try w.print("<a class=\"btn\" href=\"/files/{s}\">下載</a>", .{nm});
    try w.print("<a class=\"btn ghost\" href=\"/tree/{s}\">列出內容</a>", .{nm});
    try w.writeAll("</div>\n</li>\n");
    return true;
}

fn listFiles(io: Io, request: *http.Server.Request) !void {
    var page: Io.Writer.Allocating = .init(std.heap.page_allocator);
    defer page.deinit();
    const w = &page.writer;

    try w.writeAll(
        \\<!DOCTYPE html><html lang="zh"><head><meta charset="utf-8">
        \\<meta name="viewport" content="width=device-width,initial-scale=1">
        \\<title>檔案下載</title><style>
        \\body{font-family:system-ui,sans-serif;max-width:760px;margin:2rem auto;padding:0 1rem;line-height:1.5}
        \\h1{font-size:1.3rem}
        \\ul.cats{list-style:none;padding:0}
        \\ul.cats>li{border:1px solid #ccc;border-radius:8px;padding:.8rem 1rem;margin:.7rem 0}
        \\.cat{font-weight:600;font-size:1.05em;margin-bottom:.4rem}
        \\.f{display:flex;align-items:center;flex-wrap:wrap;gap:.5rem;margin:.35rem 0}
        \\.n{font-family:ui-monospace,monospace} .sz{color:#888;font-size:.85em}
        \\a.btn{font:inherit;padding:.3rem .7rem;border-radius:6px;border:1px solid #2b6cb0;background:#2b6cb0;color:#fff;text-decoration:none}
        \\a.btn.ghost{background:transparent;color:#2b6cb0}
        \\a.repo{display:inline-block;margin:.3rem 0;font-weight:600}
        \\.hint{color:#666;font-size:.85em}
        \\</style></head><body>
        \\
    );
    try w.print("<h1>檔案下載 — Day {s}</h1>\n", .{today_day});
    if (std.mem.eql(u8, today_day, "2")) {
        try w.print("<a class=\"repo\" href=\"{s}\" target=\"_blank\" rel=\"noopener\">📦 Day 2 GitHub Repo ↗</a>\n", .{repo_redirect});
    }
    try w.writeAll("<p class=\"hint\">點「下載」拿 <code>.zip</code>,Windows 直接雙擊開啟。「列出內容」可先看包裡有哪些檔案。</p>\n");

    var dir = try Io.Dir.cwd().openDir(io, shared_dir, .{});
    defer dir.close(io);

    var base_buf: [96]u8 = undefined;
    var shown: usize = 0;
    try w.writeAll("<ul class=\"cats\">\n");

    const src_base = std.fmt.bufPrint(&base_buf, "Day{s}.source", .{today_day}) catch "";
    if (try emitCategory(w, &dir, io, "Source", src_base)) shown += 1;

    if (expose_answer) {
        const ans_base = std.fmt.bufPrint(&base_buf, "Day{s}.answer", .{today_day}) catch "";
        if (try emitCategory(w, &dir, io, "Answer", ans_base)) shown += 1;
    }

    // Day 2's offline library bundle. Shown regardless of the answer switch; the
    // download button points at /files/dep-libs.zip (same file as /dep).
    if (std.mem.eql(u8, today_day, "2")) {
        if (try emitCategory(w, &dir, io, "Deps (離線函式庫)", "dep-libs")) shown += 1;
    }

    try w.writeAll("</ul>\n");
    if (shown == 0) try w.writeAll("<p class=\"hint\">這個 Day 目前沒有檔案。</p>\n");

    try w.writeAll("</body></html>\n");

    try request.respond(page.written(), .{
        .extra_headers = &.{.{ .name = "content-type", .value = "text/html; charset=utf-8" }},
    });
}

// Serve the pre-rendered tree listing for shared_files/<name> (built at startup).
fn serveTree(request: *http.Server.Request, name: []const u8) !void {
    if (isAnswerFile(name) and !expose_answer) {
        try redirectToTrap(request);
        return;
    }
    for (tree_docs[0..tree_docs_len]) |doc| {
        if (std.mem.eql(u8, doc.name, name)) {
            try request.respond(doc.text, .{
                .extra_headers = &.{.{ .name = "content-type", .value = "text/plain; charset=utf-8" }},
            });
            return;
        }
    }
    try request.respond("not found\n", .{ .status = .not_found });
}

// At startup, render each zip's `tree`-style listing. The entry names come from
// the zip's own central directory (parsed in-process — no external `unzip`/`tar`,
// works the same on Windows and Linux). For each zip we both (a) write the text
// to `shared_files/<base>.tree` so it's a real file clients can also read, and
// (b) cache it (keyed by the zip's name) for the /tree route. Failures are
// skipped (that zip just won't have a tree).
fn buildTreeDocs(io: Io) void {
    const alloc = std.heap.page_allocator;
    var dir = Io.Dir.cwd().openDir(io, shared_dir, .{ .iterate = true }) catch return;
    defer dir.close(io);

    // Collect the zip names first: we write `.tree` files into this same dir
    // below, and mutating a directory while iterating it is asking for trouble.
    var zip_names: [64][]const u8 = undefined;
    var nzip: usize = 0;
    var it = dir.iterate();
    while (it.next(io) catch null) |entry| {
        if (entry.kind != .file or !isZip(entry.name)) continue;
        if (nzip >= zip_names.len) break;
        zip_names[nzip] = alloc.dupe(u8, entry.name) catch continue;
        nzip += 1;
    }

    for (zip_names[0..nzip]) |zname| {
        if (tree_docs_len >= tree_docs.len) break;

        const bytes = readFileAlloc(&dir, io, zname, alloc) orelse continue;
        defer alloc.free(bytes);
        const names = zipEntryNames(alloc, bytes) catch continue;
        defer alloc.free(names);

        const tree_text = treeListing(alloc, io, zname, names) catch continue; // owned, kept in cache

        // Write shared_files/<base>.tree (base = zip name without the ".zip").
        const base = zname[0 .. zname.len - ".zip".len];
        var tn_buf: [256]u8 = undefined;
        if (std.fmt.bufPrint(&tn_buf, "{s}.tree", .{base})) |tree_name| {
            dir.writeFile(io, .{ .sub_path = tree_name, .data = tree_text }) catch {};
        } else |_| {}

        tree_docs[tree_docs_len] = .{ .name = zname, .text = tree_text };
        tree_docs_len += 1;
    }
    std.debug.print("trees built: {d}\n", .{tree_docs_len});
}

// --- `tree`-style rendering of `tar tf` output --------------------------------

const TreeNode = struct {
    name: []const u8,
    is_dir: bool = false,
    children: std.StringArrayHashMapUnmanaged(*TreeNode) = .{},

    fn child(self: *TreeNode, a: std.mem.Allocator, comp: []const u8) !*TreeNode {
        const gop = try self.children.getOrPut(a, comp);
        if (!gop.found_existing) {
            const n = try a.create(TreeNode);
            n.* = .{ .name = comp };
            gop.value_ptr.* = n;
        }
        return gop.value_ptr.*;
    }
};

const TreeCounts = struct { dirs: usize = 0, files: usize = 0 };

fn treeNameLess(_: void, a: []const u8, b: []const u8) bool {
    return std.mem.lessThan(u8, a, b);
}

fn renderTreeNode(node: *TreeNode, prefix: []const u8, w: *Io.Writer, a: std.mem.Allocator, c: *TreeCounts) !void {
    var keys = try std.ArrayList([]const u8).initCapacity(a, node.children.count());
    for (node.children.keys()) |k| keys.appendAssumeCapacity(k);
    std.mem.sort([]const u8, keys.items, {}, treeNameLess);

    for (keys.items, 0..) |k, i| {
        const ch = node.children.get(k).?;
        const last = i == keys.items.len - 1;
        try w.print("{s}{s}{s}{s}\n", .{ prefix, if (last) "└── " else "├── ", ch.name, if (ch.is_dir) "/" else "" });
        if (ch.is_dir) c.dirs += 1 else c.files += 1;
        const child_prefix = try std.fmt.allocPrint(a, "{s}{s}", .{ prefix, if (last) "    " else "│   " });
        try renderTreeNode(ch, child_prefix, w, a, c);
    }
}

// Render the listing for one archive. `names` is the newline-separated entry
// list (dirs keep their trailing '/'). On Linux we shell out to the real `tree`
// command (`tree --fromfile`) so the output is byte-for-byte what the user gets
// in a terminal; on Windows (no `tree`) — or if the command fails — we fall back
// to our own `renderTree`. `display_name` is used as the root line. Caller owns
// the returned slice.
fn treeListing(gpa: std.mem.Allocator, io: Io, display_name: []const u8, names: []const u8) ![]u8 {
    if (@import("builtin").os.tag != .windows) {
        if (treeCmd(gpa, io, display_name, names)) |t| return t else |_| {}
    }
    return renderTree(gpa, names);
}

// Run the system `tree --fromfile <listfile>`: write the entry list to a temp
// file, invoke `tree`, then swap its root line (which shows the temp path) for
// `display_name`. Errors bubble up so the caller can fall back to renderTree.
fn treeCmd(gpa: std.mem.Allocator, io: Io, display_name: []const u8, names: []const u8) ![]u8 {
    const tmp_name = ".srv-treelist.tmp";
    var cwd = Io.Dir.cwd();
    try cwd.writeFile(io, .{ .sub_path = tmp_name, .data = names });
    defer cwd.deleteFile(io, tmp_name) catch {};

    // std.process.run does NOT forward the parent's locale to the child, so `tree`
    // would otherwise sort in C/byte order (uppercase before lowercase). Pass an
    // env carrying `tree_locale` so the ordering matches what the user sees when
    // running `tree` in their own terminal. A machine lacking that locale just
    // falls back to C ordering. --charset=UTF-8 forces box-drawing connectors.
    var env = std.process.Environ.Map.init(gpa);
    defer env.deinit();
    try env.put("LC_ALL", tree_locale);
    try env.put("PATH", "/usr/bin:/bin:/usr/local/bin");

    const res = try std.process.run(gpa, io, .{
        .argv = &.{ "tree", "--charset=UTF-8", "--fromfile", tmp_name },
        .environ_map = &env,
    });
    defer gpa.free(res.stdout);
    defer gpa.free(res.stderr);
    switch (res.term) {
        .exited => |code| if (code != 0) return error.TreeFailed,
        else => return error.TreeFailed,
    }
    // Replace the first line (the temp-file path) with the archive's name.
    const nl = std.mem.indexOfScalar(u8, res.stdout, '\n') orelse return error.TreeFailed;
    return std.fmt.allocPrint(gpa, "{s}{s}", .{ display_name, res.stdout[nl..] });
}

// Turn `tar tf` output (paths, dirs ending in '/') into an indented tree with a
// "N directories, M files" summary. Caller owns the returned slice.
fn renderTree(gpa: std.mem.Allocator, tar_output: []const u8) ![]u8 {
    var arena_state = std.heap.ArenaAllocator.init(gpa);
    defer arena_state.deinit();
    const a = arena_state.allocator();

    var root: TreeNode = .{ .name = "" };
    var lines = std.mem.tokenizeScalar(u8, tar_output, '\n');
    while (lines.next()) |line0| {
        const is_dir = line0.len > 0 and line0[line0.len - 1] == '/';
        const line = std.mem.trim(u8, line0, "/");
        if (line.len == 0) continue;
        var cur = &root;
        var comps = std.mem.tokenizeScalar(u8, line, '/');
        while (comps.next()) |comp| {
            cur = try cur.child(a, comp);
            cur.is_dir = true; // any intermediate component is a directory
        }
        cur.is_dir = is_dir; // leaf: a file unless the path ended with '/'
    }

    var out: Io.Writer.Allocating = .init(gpa);
    errdefer out.deinit();
    var counts: TreeCounts = .{};
    try renderTreeNode(&root, "", &out.writer, a, &counts);
    try out.writer.print("\n{d} directories, {d} files\n", .{ counts.dirs, counts.files });
    return out.toOwnedSlice();
}

// Read an entire file from `dir` into a fresh buffer, or null on any error.
fn readFileAlloc(dir: *Io.Dir, io: Io, name: []const u8, gpa: std.mem.Allocator) ?[]u8 {
    const f = dir.openFile(io, name, .{}) catch return null;
    defer f.close(io);
    const size64 = f.length(io) catch return null;
    // `usize` is 32-bit on the x86 (32-bit) Windows build, so narrow explicitly
    // (a >4GiB bundle can't be read into memory there anyway — just bail).
    const size = std.math.cast(usize, size64) orelse return null;
    const buf = gpa.alloc(u8, size) catch return null;
    const n = f.readPositionalAll(io, buf, 0) catch {
        gpa.free(buf);
        return null;
    };
    if (n != size) {
        gpa.free(buf);
        return null;
    }
    return buf;
}

fn rd16(b: []const u8, off: usize) u16 {
    return @as(u16, b[off]) | (@as(u16, b[off + 1]) << 8);
}
fn rd32(b: []const u8, off: usize) u32 {
    return @as(u32, b[off]) | (@as(u32, b[off + 1]) << 8) |
        (@as(u32, b[off + 2]) << 16) | (@as(u32, b[off + 3]) << 24);
}

// Extract entry paths from a zip's central directory, one per line (directory
// entries keep their trailing '/'). In-process — no external unzip/tar needed.
fn zipEntryNames(gpa: std.mem.Allocator, zip: []const u8) ![]u8 {
    if (zip.len < 22) return error.BadZip;
    // The End Of Central Directory record is within the last 64K+22 bytes
    // (a zip comment may follow it), so scan backwards for its signature.
    const min = if (zip.len > 65557) zip.len - 65557 else 0;
    var i = zip.len - 22;
    var eocd: ?usize = null;
    while (true) : (i -= 1) {
        if (rd32(zip, i) == 0x06054b50) {
            eocd = i;
            break;
        }
        if (i == min) break;
    }
    const e = eocd orelse return error.BadZip;
    const count = rd16(zip, e + 10);
    var off: usize = rd32(zip, e + 16);

    var out: Io.Writer.Allocating = .init(gpa);
    errdefer out.deinit();
    var n: usize = 0;
    while (n < count) : (n += 1) {
        if (off + 46 > zip.len or rd32(zip, off) != 0x02014b50) break; // central dir header sig
        const name_len = rd16(zip, off + 28);
        const extra_len = rd16(zip, off + 30);
        const comment_len = rd16(zip, off + 32);
        const start = off + 46;
        if (start + name_len > zip.len) break;
        try out.writer.writeAll(zip[start .. start + name_len]);
        try out.writer.writeByte('\n');
        off = start + name_len + extra_len + comment_len;
    }
    return out.toOwnedSlice();
}

fn contentTypeFor(name: []const u8) []const u8 {
    if (isZip(name)) return "application/zip";
    return "application/octet-stream";
}

// Stream one of this server's Windows builds (`exe_name`) from the working dir.
fn serveExe(io: Io, request: *http.Server.Request, exe_name: []const u8) !void {
    const file = Io.Dir.cwd().openFile(io, exe_name, .{}) catch {
        try request.respond("not found\n", .{ .status = .not_found });
        return;
    };
    defer file.close(io);

    const size = try file.length(io);

    var cd_buf: [128]u8 = undefined;
    const cd = std.fmt.bufPrint(&cd_buf, "attachment; filename=\"{s}\"", .{exe_name}) catch "attachment";

    var file_buf: [8192]u8 = undefined;
    var file_reader = file.reader(io, &file_buf);

    var body_buf: [8192]u8 = undefined;
    var body = try request.respondStreaming(&body_buf, .{
        .content_length = size,
        .respond_options = .{
            .extra_headers = &.{
                .{ .name = "content-type", .value = "application/vnd.microsoft.portable-executable" },
                .{ .name = "content-disposition", .value = cd },
            },
        },
    });
    _ = try file_reader.interface.streamRemaining(&body.writer);
    try body.end();
    try request.server.out.flush();
}

// Stream the raw bytes of shared_files/<name>, forcing a download. Locked answer
// files are bounced to the trap instead.
fn serveRaw(io: Io, request: *http.Server.Request, name: []const u8) !void {
    if (isAnswerFile(name) and !expose_answer) {
        std.debug.print("  answer locked: '{s}' -> trap\n", .{name});
        try redirectToTrap(request);
        return;
    }
    // Reject anything that could escape shared_files.
    if (name.len == 0 or
        std.mem.indexOfScalar(u8, name, '/') != null or
        std.mem.indexOf(u8, name, "..") != null)
    {
        try request.respond("bad request\n", .{ .status = .bad_request });
        return;
    }

    var dir = try Io.Dir.cwd().openDir(io, shared_dir, .{});
    defer dir.close(io);

    const file = dir.openFile(io, name, .{}) catch {
        try request.respond("not found\n", .{ .status = .not_found });
        return;
    };
    defer file.close(io);

    const size = try file.length(io);

    var cd_buf: [512]u8 = undefined;
    const cd = std.fmt.bufPrint(&cd_buf, "attachment; filename=\"{s}\"", .{name}) catch "attachment";

    var file_buf: [8192]u8 = undefined;
    var file_reader = file.reader(io, &file_buf);

    var body_buf: [8192]u8 = undefined;
    var body = try request.respondStreaming(&body_buf, .{
        .content_length = size,
        .respond_options = .{
            .extra_headers = &.{
                .{ .name = "content-type", .value = contentTypeFor(name) },
                .{ .name = "content-disposition", .value = cd },
            },
        },
    });
    _ = try file_reader.interface.streamRemaining(&body.writer);
    try body.end();
    try request.server.out.flush();
}
