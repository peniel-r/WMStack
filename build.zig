const std = @import("std");

pub fn build(b: *std.Build) !void {
    const target = b.standardTargetOptions(.{});
    const optimize = b.option(std.lang.Optimize, "optimize", "Optimization mode (default: fast)") orelse .fast;
    const release = b.option(bool, "release", "Build release version without the -dev suffix") orelse false;
    const sanitize = b.option(bool, "sanitize", "Enable undefined-behavior checks") orelse false;
    const console = b.option(bool, "console", "Attach a console window instead of silent system tray mode (default: false)") orelse false;
    if (target.result.os.tag != .windows) return error.UnsupportedOperatingSystem;
    const version: []const u8 = if (release) "0.1.0" else "0.1.0-dev";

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
            "src/zones.c",
            "src/overlay.c",
            "src/hooks.c",
            "src/tray.c",
        },
        .flags = &.{ "-std=c23", "-O2", "-Wall", "-Wextra", "-pedantic" },
    });
    exe.root_module.addCMacro("WMSTACK_VERSION", b.fmt("\"{s}\"", .{version}));
    exe.subsystem = if (console) .console else .windows;
    for ([_][]const u8{ "user32", "gdi32", "dwmapi", "shell32", "advapi32" }) |name| {
        exe.root_module.linkSystemLibrary(name, .{});
    }
    b.installArtifact(exe);
    b.getInstallStep().dependOn(&b.addInstallFile(b.path("wmstack.toml"), "wmstack.example.toml").step);
    b.getInstallStep().dependOn(&b.addInstallFile(toml_dep.path("LICENSE"), "licenses/tomlc17.txt").step);

    const run = b.addRunArtifact(exe);
    run.step.dependOn(b.getInstallStep());
    run.addPassthruArgs();
    b.step("run", "Build and run WMStack (arguments after --)").dependOn(&run.step);
}
