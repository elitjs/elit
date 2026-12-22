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

export const DEVLANG_MAIN_SOURCE = resolve(PACKAGE_ROOT, 'desktop', 'devlang', 'main.dev');
export const DEVLANG_SHELL_SOURCE = resolve(PACKAGE_ROOT, 'desktop', 'devlang', 'shell.dev');
const DEVLANG_DIR = resolve(PACKAGE_ROOT, 'desktop', 'devlang');

/**
 * The DevLang source runtime executes the shell directly; no build step
 * exists (native compilation rejects runtime-only stdlib modules and
 * bundling rejects FFI extern declarations).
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

export function ensureDesktopBinary(options: EnsureBinaryOptions): string {
    const overriddenBinary = resolveDesktopBinaryOverridePath(options.binaryPath, 'ELIT_DESKTOP_BINARY_PATH');
    if (overriddenBinary) {
        if (!existsSync(overriddenBinary)) {
            throw new Error();
        }

        return overriddenBinary;
    }

    /* The DevLang runtime (d.exe) executes the shell sources directly; the
       FFI shim (elitwin.dll) is auto-prepared or already adjacent. */
    return resolveDevLangExecutable();
}

export function ensureDesktopNativeBinary(options: EnsureNativeBinaryOptions): string {
    return ensureDesktopBinary({
        runtime: 'node',
        binaryPath: options.binaryPath,
        cargoTargetDir: options.cargoTargetDir,
        release: options.release,
        entryPath: options.entryPath,
    });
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
