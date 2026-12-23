import { createRequire } from 'node:module';
import { resolve } from 'node:path';

import { PACKAGE_ROOT } from './shared';

interface DesktopIconRasterModule {
    normalizeDesktopIcon(iconPath: string, options?: { entryDir?: string; size?: number }): string | null;
}

let iconRasterModule: DesktopIconRasterModule | null | undefined;

function loadIconRasterModule(): DesktopIconRasterModule | null {
    if (iconRasterModule !== undefined) {
        return iconRasterModule;
    }
    try {
        const requireFromPackage = createRequire(resolve(PACKAGE_ROOT, 'package.json'));
        iconRasterModule = requireFromPackage(resolve(PACKAGE_ROOT, 'desktop', 'devlang', 'icon-raster.cjs')) as DesktopIconRasterModule;
    } catch {
        iconRasterModule = null;
    }
    return iconRasterModule;
}

/**
 * Normalize a desktop window icon for the native shim: resolve relative to the
 * entry directory, rasterize SVG to PNG, and convert ICO to PNG on macOS.
 * Returns the input path unchanged when the icon cannot be resolved.
 */
export function normalizeDesktopIconPath(iconPath: string, entryDir?: string): string {
    const module = loadIconRasterModule();
    if (!module) {
        return iconPath;
    }
    try {
        const normalized = module.normalizeDesktopIcon(iconPath, entryDir ? { entryDir } : {});
        return normalized || iconPath;
    } catch {
        return iconPath;
    }
}
