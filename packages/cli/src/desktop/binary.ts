import { spawn, spawnSync } from 'node:child_process';
import { copyFileSync, existsSync, mkdirSync, readdirSync, statSync } from 'node:fs';
import { join, resolve } from 'node:path';

import {
    PACKAGE_ROOT,
    type DesktopRuntimeName,
    type EnsureBinaryOptions,
    type EnsureNativeBinaryOptions,
} from './shared';
import { resolveDesktopBinaryOverridePath, resolveDesktopCargoTargetBaseDir, resolveDesktopIcon } from './support';

const DEVLANG_SHELL_SOURCE = resolve(PACKAGE_ROOT, 'desktop', 'devlang', 'shell.dev');
const DEVLANG_DIR = resolve(PACKAGE_ROOT, 'desktop', 'devlang');

/**
 * DevLang desktop shell runtime dependencies copied beside the bundled
 * executable: the Win32 FFI shim, the arch-specific WebView2 loader, and the
 * JS shim bridge. `webview2/` carries the SDK loaders (arm64 + x64); the
 * matching one is selected for the host architecture.
 */
function resolveDevLangExecutable(): string {
    const override = process.env.ELIT_DEVLANG_EXE;
    if (override && existsSync(override)) {
        return override;
    }

    const sibling = resolve(PACKAGE_ROOT, '..', '..', 'DevLang', 'target', 'release',
        isWindowsTarget() ? 'd.exe' : 'd');
    if (existsSync(sibling)) {
        return sibling;
    }

    return 'd';
}

function desktopDevLangOutputDir(configuredTargetDir?: string): string {
    return resolve(resolveDesktopCargoTargetBaseDir(
        PACKAGE_ROOT,
        process.cwd(),
        {
            ...process.env,
            ...(configuredTargetDir ? { ELIT_DESKTOP_CARGO_TARGET_DIR: configuredTargetDir } : {}),
        },
    ), 'native');
}

export function ensureDesktopBinary(options: EnsureBinaryOptions): string {
    const overriddenBinary = resolveDesktopBinaryOverridePath(options.binaryPath, 'ELIT_DESKTOP_BINARY_PATH');
    if (overriddenBinary) {
        if (!existsSync(overriddenBinary)) {
            throw new Error(`Configured desktop runtime binary was not found: ${overriddenBinary}`);
        }

        return overriddenBinary;
    }

    let binary = findDesktopBinary(options.release, options.triple, options.cargoTargetDir);

    if (!binary || isDesktopBuildStale(binary)) {
        buildDesktopRuntime(options);
        binary = findDesktopBinary(options.release, options.triple, options.cargoTargetDir);
    }

    if (!binary) {
        throw new Error('Desktop runtime binary was not found after the DevLang bundle build completed.');
    }

    return binary;
}

export function ensureDesktopNativeBinary(options: EnsureNativeBinaryOptions): string {
    const overriddenBinary = resolveDesktopBinaryOverridePath(options.binaryPath, 'ELIT_DESKTOP_NATIVE_BINARY_PATH');
    if (overriddenBinary) {
        if (!existsSync(overriddenBinary)) {
            throw new Error(`Configured desktop native runtime binary was not found: ${overriddenBinary}`);
        }

        return overriddenBinary;
    }

    let binary = findDesktopNativeBinary(options.release, options.triple, options.cargoTargetDir);

    if (!binary || isDesktopBuildStale(binary)) {
        buildDesktopNativeRuntime(options);
        binary = findDesktopNativeBinary(options.release, options.triple, options.cargoTargetDir);
    }

    if (!binary) {
        throw new Error('Desktop native runtime binary was not found after the DevLang bundle build completed.');
    }

    return binary;
}

function buildDesktopRuntime(options: EnsureBinaryOptions): void {
    const devlangExe = resolveDevLangExecutable();
    const outDir = desktopDevLangOutputDir(options.cargoTargetDir);
    const binIsWindows = isWindowsTarget(options.triple);
    const outFile = join(outDir, binIsWindows ? 'elit-desktop.exe' : 'elit-desktop');
    const entrySource = DEVLANG_SHELL_SOURCE;

    mkdirSync(outDir, { recursive: true });

    const result = spawnSync(devlangExe, [
        'bundle', entrySource, '-o', outFile,
    ], {
        cwd: resolve(PACKAGE_ROOT, '..', '..'),
        stdio: 'inherit',
        windowsHide: true,
    });

    if (result.error) {
        if ((result.error as NodeJS.ErrnoException).code === 'ENOENT') {
            throw new Error('The DevLang CLI (d) is required for desktop mode but was not found. Install DevLang or set ELIT_DEVLANG_EXE.');
        }

        throw result.error;
    }

    if (result.status !== 0) {
        process.exit(result.status ?? 1);
    }

    copyShellRuntimeAssets(outDir, binIsWindows);
}

function buildDesktopNativeRuntime(options: EnsureNativeBinaryOptions): void {
    const devlangExe = resolveDevLangExecutable();
    const outDir = desktopDevLangOutputDir(options.cargoTargetDir);
    const binIsWindows = isWindowsTarget(options.triple);
    const outFile = join(outDir, binIsWindows ? 'elit-desktop-native.exe' : 'elit-desktop-native');
    const entrySource = resolve(PACKAGE_ROOT, 'desktop', 'devlang', 'main.dev');

    mkdirSync(outDir, { recursive: true });

    const result = spawnSync(devlangExe, [
        'bundle', entrySource, '-o', outFile,
    ], {
        cwd: resolve(PACKAGE_ROOT, '..', '..'),
        stdio: 'inherit',
        windowsHide: true,
    });

    if (result.error) {
        if ((result.error as NodeJS.ErrnoException).code === 'ENOENT') {
            throw new Error('The DevLang CLI (d) is required for desktop native mode but was not found. Install DevLang or set ELIT_DEVLANG_EXE.');
        }

        throw result.error;
    }

    if (result.status !== 0) {
        process.exit(result.status ?? 1);
    }

    copyShellRuntimeAssets(outDir, binIsWindows);
}

function copyShellRuntimeAssets(outDir: string, binIsWindows: boolean): void {
    const loaderSubdir = process.arch === 'arm64' ? 'arm64' : 'x64';
    const assets = [
        { from: join(DEVLANG_DIR, 'elitwin.dll'), to: 'elitwin.dll' },
        { from: join(DEVLANG_DIR, 'webview2', 'build', 'native', loaderSubdir, 'WebView2Loader.dll'), to: 'WebView2Loader.dll' },
        { from: join(DEVLANG_DIR, 'wag-shim.js'), to: 'wag-shim.js' },
    ];

    for (const asset of assets) {
        if (existsSync(asset.from)) {
            copyFileSync(asset.from, join(outDir, asset.to));
        }
    }
    void binIsWindows;
}

function findDesktopBinary(
    release: boolean,
    triple?: string,
    configuredTargetDir?: string,
): string | null {
    const targetDir = desktopDevLangOutputDir(configuredTargetDir);
    const binaryName = isWindowsTarget(triple) ? 'elit-desktop.exe' : 'elit-desktop';
    const candidate = join(targetDir, binaryName);

    return existsSync(candidate) ? candidate : null;
}

function findDesktopNativeBinary(
    release: boolean,
    triple?: string,
    configuredTargetDir?: string,
): string | null {
    const targetDir = desktopDevLangOutputDir(configuredTargetDir);
    const binaryName = isWindowsTarget(triple) ? 'elit-desktop-native.exe' : 'elit-desktop-native';
    const candidate = join(targetDir, binaryName);

    return existsSync(candidate) ? candidate : null;
}

function isDesktopBuildStale(binaryPath: string): boolean {
    if (!existsSync(binaryPath)) {
        return true;
    }

    return statSync(binaryPath).mtimeMs < getLatestDevLangInputMtime();
}

let latestDevLangInputMtime: number | undefined;

function getLatestDevLangInputMtime(): number {
    if (latestDevLangInputMtime !== undefined) {
        return latestDevLangInputMtime;
    }

    latestDevLangInputMtime = Math.max(
        getPathModifiedTime(DEVLANG_SHELL_SOURCE),
        getPathModifiedTime(resolve(PACKAGE_ROOT, 'desktop', 'devlang', 'elitwin.c')),
        getPathModifiedTime(resolve(PACKAGE_ROOT, 'desktop', 'devlang', 'elitwebview.cpp')),
        getPathModifiedTime(resolve(PACKAGE_ROOT, 'desktop', 'devlang', 'wag-shim.js')),
    );
    return latestDevLangInputMtime;
}

function getPathModifiedTime(path: string): number {
    if (!existsSync(path)) {
        return 0;
    }

    const stats = statSync(path);
    if (!stats.isDirectory()) {
        return stats.mtimeMs;
    }

    let latest = stats.mtimeMs;
    for (const entry of readdirSync(path, { withFileTypes: true })) {
        latest = Math.max(latest, getPathModifiedTime(join(path, entry.name)));
    }

    return latest;
}

export function isWindowsTarget(triple?: string): boolean {
    return triple ? triple.includes('windows') : process.platform === 'win32';
}

export function spawnDesktopProcess(binary: string, args: string[]): Promise<number> {
    return new Promise((resolvePromise, rejectPromise) => {
        const child = spawn(binary, args, {
            stdio: 'inherit',
            windowsHide: true,
        });

        child.once('error', rejectPromise);
        child.once('close', (code) => {
            resolvePromise(code ?? 1);
        });
    });
}
