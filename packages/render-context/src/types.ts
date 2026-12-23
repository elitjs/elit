import type { VNode } from '@elitjs/core';

export type RenderRuntimeTarget = 'web' | 'desktop' | 'mobile' | 'unknown';

export interface DesktopInteractionOutputOptions {
    file?: string;
    stdout?: boolean;
    emitReady?: boolean;
}

export interface DesktopRenderOptions {
    title?: string;
    width?: number;
    height?: number;
    x?: number;
    y?: number;
    center?: boolean;
    maximized?: boolean;
    /** Set false for a borderless window with an app-drawn title bar. */
    decorations?: boolean;
    resizable?: boolean;
    minimizable?: boolean;
    maximizable?: boolean;
    closable?: boolean;
    alwaysOnTop?: boolean;
    icon?: string;
    autoClose?: boolean;
    interactionOutput?: DesktopInteractionOutputOptions;
}

export interface CapturedRenderState {
    rootElement: string | unknown;
    target: RenderRuntimeTarget;
    vNode: VNode;
}