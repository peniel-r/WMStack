const std = @import("std");

// No C++ library is linked
const icon_flags: []const []const u8 = &.{ "-std=c++23", "-O2", "-fno-exceptions", "-fno-rtti", "-Wall", "-Wextra" };

pub fn build(b: *std.Build) !void {
    const target = b.standardTargetOptions(.{});
    const optimize = b.option(std.lang.Optimize, "optimize", "Optimization mode (default: fast)") orelse .fast;
    const release = b.option(bool, "release", "Build release version without the -dev suffix") orelse false;
    const sanitize = b.option(bool, "sanitize", "Enable undefined-behavior checks") orelse false;
    const console = b.option(bool, "console", "Attach a console window instead of silent system tray mode (default: false)") orelse false;
    if (target.result.os.tag != .windows) return error.UnsupportedOperatingSystem;
    const version: []const u8 = if (release) "0.7.0" else "0.7.0-dev";

    const toml_dep = b.dependency("tomlc17", .{});
    const toml_lib = b.addLibrary(.{
        .name = "tomlc17",
        .linkage = .static,
        .root_module = b.createModule(.{
            .target = target,
            .optimize = optimize,
            .link_libc = true,
            .sanitize_c = if (sanitize) .full else .off,
        }),
    });
    toml_lib.root_module.addCSourceFile(.{
        .file = toml_dep.path("src/tomlc17.c"),
        .flags = &.{"-std=c17"},
    });
    toml_lib.installHeadersDirectory(toml_dep.path("src"), "", .{ .include_extensions = &.{".h"} });

    const exe = b.addExecutable(.{
        .name = "wmstack",
        .root_module = b.createModule(.{
            .target = target,
            .optimize = optimize,
            .link_libc = true,
            .sanitize_c = if (sanitize) .full else .off,
        }),
    });
    exe.root_module.linkLibrary(toml_lib);
    exe.root_module.addIncludePath(b.path("src"));
    exe.root_module.addCSourceFiles(.{
        .files = &.{
            "src/main.c",
            "src/config.c",
            "src/config_edit.c",
            "src/settings.c",
            "src/desktops.c",
            "src/zones.c",
            "src/overlay.c",
            "src/motion.c",
            "src/hooks.c",
            "src/tray.c",
            "src/ipc.c",
            "src/ipc_client.c",
            "src/panel.c",
            "src/editor.c",
            "src/session.c",
        },
        .flags = &.{ "-std=c23", "-O2", "-Wall", "-Wextra", "-pedantic" },
    });
    exe.root_module.addCSourceFile(.{ .file = b.path("src/icons.cpp"), .flags = icon_flags });
    exe.root_module.addWin32ResourceFile(.{
        .file = b.path("src/wmstack.rc"),
        .include_paths = &.{b.path("src")},
    });
    exe.root_module.addCMacro("WMSTACK_VERSION", b.fmt("\"{s}\"", .{version}));
    exe.subsystem = if (console) .console else .windows;
    for ([_][]const u8{ "user32", "gdi32", "dwmapi", "shell32", "advapi32", "ole32", "uuid", "shcore" }) |name| {
        exe.root_module.linkSystemLibrary(name, .{});
    }
    b.installArtifact(exe);

    // Lightweight console-subsystem IPC client (`wmstackc.exe`) for status bars and scripts:
    // avoids Windows' GUI-subsystem IDC_APPSTARTING cursor spinner when polled with CREATE_NO_WINDOW.
    const ctl = b.addExecutable(.{
        .name = "wmstackc",
        .root_module = b.createModule(.{
            .target = target,
            .optimize = optimize,
            .link_libc = true,
            .sanitize_c = if (sanitize) .full else .off,
        }),
    });
    ctl.root_module.addIncludePath(b.path("src"));
    ctl.root_module.addCSourceFile(.{
        .file = b.path("src/ipc_client.c"),
        .flags = &.{ "-std=c23", "-O2", "-Wall", "-Wextra", "-pedantic", "-DWMSTACKC_STANDALONE=1" },
    });
    ctl.subsystem = .console;
    ctl.root_module.linkSystemLibrary("user32", .{});
    b.installArtifact(ctl);
    b.getInstallStep().dependOn(&b.addInstallFile(b.path("wmstack.toml"), "wmstack.example.toml").step);
    b.getInstallStep().dependOn(&b.addInstallFile(toml_dep.path("LICENSE"), "licenses/tomlc17.txt").step);
    // Beside the program, not in it: their license lets users replace them
    b.installDirectory(.{ .source_dir = b.path("icons"), .install_dir = .bin, .install_subdir = "icons" });

    const desktop_tests = [_]struct {
        name: []const u8,
        sources: []const []const u8,
        with_config: bool,
    }{
        .{ .name = "virtual_desktops", .sources = &.{ "tests/virtual_desktops.c", "src/motion.c" }, .with_config = false },
        .{ .name = "cross_monitor", .sources = &.{ "tests/cross_monitor.c", "src/desktops.c", "src/motion.c" }, .with_config = false },
        .{ .name = "desktop_config", .sources = &.{ "tests/desktop_config.c", "src/config.c", "src/config_edit.c" }, .with_config = true },
    };
    const compile_step = b.step("test-compile", "Compile every test without running it");
    const test_step = b.step("test-desktops", "Run virtual desktop and configuration regression tests");
    var previous_test: ?*std.Build.Step = null;
    for (desktop_tests) |desktop_test| {
        const test_exe = b.addExecutable(.{
            .name = desktop_test.name,
            .root_module = b.createModule(.{
                .target = target,
                .optimize = optimize,
                .link_libc = true,
                .sanitize_c = if (sanitize) .full else .off,
            }),
        });
        test_exe.subsystem = .console;
        test_exe.root_module.addIncludePath(b.path("src"));
        test_exe.root_module.addCSourceFiles(.{
            .files = desktop_test.sources,
            .flags = &.{ "-std=c23", "-Wall", "-Wextra", "-pedantic" },
        });
        if (desktop_test.with_config) {
            test_exe.root_module.linkLibrary(toml_lib);
        }
        for ([_][]const u8{ "user32", "gdi32", "dwmapi", "shell32", "advapi32", "ole32", "uuid", "shcore" }) |name| {
            test_exe.root_module.linkSystemLibrary(name, .{});
        }
        compile_step.dependOn(&test_exe.step);
        const test_run = b.addRunArtifact(test_exe);
        // Live window tests share the foreground input queue, so run them serially.
        if (previous_test) |previous| {
            test_run.step.dependOn(previous);
        }
        previous_test = &test_run.step;
        test_step.dependOn(&test_run.step);
    }

    const look_test = b.addExecutable(.{
        .name = "look",
        .root_module = b.createModule(.{
            .target = target,
            .optimize = optimize,
            .link_libc = true,
            .sanitize_c = if (sanitize) .full else .off,
        }),
    });
    look_test.subsystem = .console;
    look_test.root_module.addCSourceFiles(.{
        .files = &.{ "tests/look.c", "src/motion.c" },
        .flags = &.{ "-std=c23", "-Wall", "-Wextra", "-pedantic" },
    });
    for ([_][]const u8{ "user32", "dwmapi", "shcore" }) |name| {
        look_test.root_module.linkSystemLibrary(name, .{});
    }
    compile_step.dependOn(&look_test.step);
    const look_step = b.step("test-look", "Check springs, durations, readable colors and dynamic layouts; opens no windows");
    look_step.dependOn(&b.addRunArtifact(look_test).step);

    const tiles_test = b.addExecutable(.{
        .name = "tiles",
        .root_module = b.createModule(.{
            .target = target,
            .optimize = optimize,
            .link_libc = true,
            .sanitize_c = if (sanitize) .full else .off,
        }),
    });
    tiles_test.subsystem = .console;
    tiles_test.root_module.addCSourceFile(.{
        .file = b.path("tests/tiles.c"),
        .flags = &.{ "-std=c23", "-Wall", "-Wextra", "-pedantic" },
    });
    compile_step.dependOn(&tiles_test.step);
    look_step.dependOn(&b.addRunArtifact(tiles_test).step);

    // Its windows are on a desktop that is never shown
    const dynamic_test = b.addExecutable(.{
        .name = "dynamic_layouts",
        .root_module = b.createModule(.{
            .target = target,
            .optimize = optimize,
            .link_libc = true,
            .sanitize_c = if (sanitize) .full else .off,
        }),
    });
    dynamic_test.subsystem = .console;
    dynamic_test.root_module.addCSourceFiles(.{
        .files = &.{ "tests/dynamic_layouts.c", "src/desktops.c", "src/motion.c" },
        .flags = &.{ "-std=c23", "-Wall", "-Wextra", "-pedantic" },
    });
    for ([_][]const u8{ "user32", "gdi32", "dwmapi", "shell32", "advapi32", "ole32", "uuid", "shcore" }) |name| {
        dynamic_test.root_module.linkSystemLibrary(name, .{});
    }
    compile_step.dependOn(&dynamic_test.step);
    b.step("test-dynamic", "Check dynamic layouts with windows on an invisible desktop").dependOn(&b.addRunArtifact(dynamic_test).step);

    // Session restore, also on an invisible desktop, with its own %APPDATA%
    const session_test = b.addExecutable(.{
        .name = "session",
        .root_module = b.createModule(.{
            .target = target,
            .optimize = optimize,
            .link_libc = true,
            .sanitize_c = if (sanitize) .full else .off,
        }),
    });
    session_test.subsystem = .console;
    session_test.root_module.addIncludePath(b.path("src"));
    session_test.root_module.addCSourceFiles(.{
        .files = &.{ "tests/session.c", "src/session.c", "src/motion.c" },
        .flags = &.{ "-std=c23", "-Wall", "-Wextra", "-pedantic" },
    });
    session_test.root_module.linkLibrary(toml_lib);
    for ([_][]const u8{ "user32", "gdi32", "dwmapi", "shell32", "advapi32", "ole32", "uuid", "shcore" }) |name| {
        session_test.root_module.linkSystemLibrary(name, .{});
    }
    compile_step.dependOn(&session_test.step);
    b.step("test-session", "Save and restore stacks, workspaces and floats with windows on an invisible desktop").dependOn(&b.addRunArtifact(session_test).step);

    const feature_tests = [_]struct {
        name: []const u8,
        step: []const u8,
        description: []const u8,
    }{
        .{ .name = "resize_and_ipc", .step = "test-features", .description = "Run keyboard zone resize and IPC regression tests" },
        .{ .name = "window_events", .step = "test-events", .description = "Run live minimize, hide and maximize tests against another process" },
        .{ .name = "selection_border", .step = "test-border", .description = "Run live selection border visibility tests" },
    };
    for (feature_tests) |feature_test| {
        const feat_test = b.addExecutable(.{
            .name = feature_test.name,
            .root_module = b.createModule(.{
                .target = target,
                .optimize = optimize,
                .link_libc = true,
                .sanitize_c = if (sanitize) .full else .off,
            }),
        });
        feat_test.subsystem = .console;
        feat_test.root_module.addIncludePath(b.path("src"));
        feat_test.root_module.addCSourceFiles(.{
            .files = &.{
                b.fmt("tests/{s}.c", .{feature_test.name}),
                "src/config.c",
                "src/config_edit.c",
                "src/settings.c",
                "src/desktops.c",
                "src/zones.c",
                "src/motion.c",
                "src/hooks.c",
                "src/tray.c",
                "src/ipc.c",
                "src/ipc_client.c",
                "src/panel.c",
                "src/editor.c",
                "src/session.c",
            },
            .flags = &.{ "-std=c23", "-Wall", "-Wextra", "-pedantic" },
        });
        feat_test.root_module.addCSourceFile(.{ .file = b.path("src/icons.cpp"), .flags = icon_flags });
        // selection_border includes overlay.c itself, to see the border's parts
        if (!std.mem.eql(u8, feature_test.name, "selection_border")) {
            feat_test.root_module.addCSourceFile(.{
                .file = b.path("src/overlay.c"),
                .flags = &.{ "-std=c23", "-Wall", "-Wextra", "-pedantic" },
            });
        }
        feat_test.root_module.linkLibrary(toml_lib);
        compile_step.dependOn(&feat_test.step);
        for ([_][]const u8{ "user32", "gdi32", "dwmapi", "shell32", "advapi32", "ole32", "uuid", "shcore" }) |name| {
            feat_test.root_module.linkSystemLibrary(name, .{});
        }
        const feat_run = b.addRunArtifact(feat_test);
        b.step(feature_test.step, feature_test.description).dependOn(&feat_run.step);
    }

    // Drives the real wmstack.exe, so it must not be running already
    const live_test = b.addExecutable(.{
        .name = "live_app",
        .root_module = b.createModule(.{
            .target = target,
            .optimize = optimize,
            .link_libc = true,
            .sanitize_c = if (sanitize) .full else .off,
        }),
    });
    live_test.subsystem = .console;
    live_test.root_module.addCSourceFiles(.{
        .files = &.{ "tests/live_app.c", "src/ipc_client.c" },
        .flags = &.{ "-std=gnu23", "-Wall", "-Wextra" },
    });
    for ([_][]const u8{ "user32", "gdi32", "dwmapi", "shcore" }) |name| {
        live_test.root_module.linkSystemLibrary(name, .{});
    }
    compile_step.dependOn(&live_test.step);
    for ([_][3][]const u8{
        .{ "recovery", "test-recovery", "Kill and crash the real wmstack.exe and check that its windows come back" },
        .{ "displays", "test-displays", "Move windows between monitors and turn one off for a few seconds" },
        .{ "tiling", "test-tiling", "Open, close, resize and swap windows in dynamic layouts" },
        // test-session is taken by tests/session.c
        .{ "session", "test-restart", "Quit, kill and restart the real wmstack.exe and check that windows go back to their places" },
    }) |live| {
        const live_run = b.addRunArtifact(live_test);
        live_run.addArtifactArg(exe);
        live_run.addArg(live[0]);
        live_run.has_side_effects = true;
        b.step(live[1], live[2]).dependOn(&live_run.step);
    }

    const run = b.addRunArtifact(exe);
    run.step.dependOn(b.getInstallStep());
    run.addPassthruArgs();
    b.step("run", "Build and run WMStack (arguments after --)").dependOn(&run.step);
}
