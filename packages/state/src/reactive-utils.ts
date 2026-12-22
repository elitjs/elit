import type { Child, Props, State, VNode } from '@elitjs/core';
import { dom, prevPropsMap, snapshotProps } from '@elitjs/dom';

export const scheduleRAFUpdate = (rafId: number | null, updateFn: () => void): number => {
    if (rafId) {
        cancelAnimationFrame(rafId);
        clearTimeout(rafId);
    }

    // requestAnimationFrame is paused while the document is hidden, so without
    // a fallback state-driven updates would stall until the tab is visible
    // again. Use a timer when hidden so realtime updates keep flowing.
    // clearTimeout/cancelAnimationFrame are both no-ops for ids of the other
    // kind, so cancelling the previous handle works regardless of which path
    // scheduled it.
    if (typeof document !== 'undefined' && document.hidden) {
        return setTimeout(updateFn, 0) as unknown as number;
    }

    return requestAnimationFrame(() => {
        updateFn();
    });
};

export const renderToFragment = (content: VNode | Child | Child[], isVNode?: boolean): DocumentFragment => {
    const fragment = document.createDocumentFragment();

    if (Array.isArray(content)) {
        for (const child of content) {
            dom.renderToDOM(child, fragment);
        }
    } else if (isVNode && content && typeof content === 'object' && 'tagName' in content) {
        const { children } = content as VNode;
        for (const child of children ?? []) {
            dom.renderToDOM(child, fragment);
        }
    } else {
        dom.renderToDOM(content, fragment);
    }

    return fragment;
};

const isFormControl = (el: any): el is HTMLInputElement | HTMLTextAreaElement | HTMLSelectElement =>
    el instanceof HTMLInputElement || el instanceof HTMLTextAreaElement || el instanceof HTMLSelectElement;

const isStateValue = (value: any): value is State<any> =>
    value && typeof value === 'object' && 'value' in value && 'subscribe' in value && typeof value.subscribe === 'function';

const isVNodeValue = (value: any): value is VNode =>
    value && typeof value === 'object' && 'tagName' in value && typeof value.tagName === 'string';

const isDangerouslySetInnerHTMLKey = (key: string): boolean =>
    key.charCodeAt(0) === 100 && key.length > 20;

const removeProp = (element: HTMLElement | SVGElement, key: string): void => {
    if (key === 'class' || key === 'className') {
        if ((element as HTMLElement).className !== '') {
            (element as HTMLElement).className = '';
        }
    } else if (key === 'style') {
        (element as HTMLElement).style.cssText = '';
    } else if (key.startsWith('on')) {
        if ((element as any)[key.toLowerCase()] != null) {
            (element as any)[key.toLowerCase()] = null;
        }
    } else if (key === 'value' && isFormControl(element)) {
        if (element.value !== '') {
            element.value = '';
        }
    } else if (key === 'checked' && element instanceof HTMLInputElement) {
        if (element.checked) {
            element.checked = false;
        }
    } else if (element.hasAttribute(key)) {
        element.removeAttribute(key);
    }
};

export const updateElementProps = (element: HTMLElement | SVGElement, props: Props): void => {
    const prev = prevPropsMap.get(element);

    if (prev) {
        for (const key in prev) {
            if (key === 'ref') continue;
            if (!(key in props)) {
                removeProp(element, key);
            }
        }
    }

    for (const key in props) {
        const value = props[key];
        if (key === 'ref') {
            continue;
        }

        if (isStateValue(value)) {
            continue;
        }

        // Diff against the previous snapshot first: when a prop is unchanged we skip
        // every DOM read/write. This makes idempotent re-renders (the common case for
        // reactive nodes driven by a shared state, e.g. row selection) nearly free.
        if (prev && key in prev && propUnchanged(element, key, value, prev[key])) {
            continue;
        }

        if (key === 'class' || key === 'className') {
            const next = Array.isArray(value) ? value.join(' ') : (value || '');
            if ((element as HTMLElement).className !== next) {
                (element as HTMLElement).className = next;
            }
        } else if (key === 'style') {
            const style = (element as HTMLElement).style;
            if (typeof value === 'string') {
                if (style.cssText !== value) {
                    style.cssText = value;
                }
            } else if (value && typeof value === 'object') {
                const prevStyle = prev && typeof (prev as any).style === 'object' ? (prev as any).style : null;
                if (prevStyle) {
                    for (const sk in prevStyle) {
                        if (!(sk in value)) (style as any)[sk] = '';
                    }
                }
                for (const sk in value) {
                    (style as any)[sk] = value[sk];
                }
            }
        } else if (key.startsWith('on')) {
            (element as any)[key.toLowerCase()] = value;
        } else if (isDangerouslySetInnerHTMLKey(key) && value && typeof value === 'object' && '__html' in value) {
            const html = String((value as any).__html);
            if ((element as HTMLElement).innerHTML !== html) {
                (element as HTMLElement).innerHTML = html;
            }
        } else if (key === 'value' && isFormControl(element)) {
            const next = value == null ? '' : String(value);
            if (element.value !== next) {
                element.value = next;
            }
        } else if (key === 'checked' && element instanceof HTMLInputElement) {
            const next = Boolean(value);
            if (element.checked !== next) {
                element.checked = next;
            }
        } else if (value == null || value === false) {
            if (element.hasAttribute(key)) {
                element.removeAttribute(key);
            }
        } else {
            const next = String(value === true ? '' : value);
            if (element.getAttribute(key) !== next) {
                element.setAttribute(key, next);
            }
        }
    }

    prevPropsMap.set(element, snapshotProps(props));
};

// Returns true when `value` is equivalent to the previously applied prop stored in the
// snapshot, so the DOM does not need to be touched at all.
const propUnchanged = (
    element: HTMLElement | SVGElement,
    key: string,
    value: any,
    oldValue: any,
): boolean => {
    if (value === oldValue) return true;
    const c = key.charCodeAt(0);

    if (c === 99 && (key.length < 6 || key[5] === 'N')) {
        // class/className: snapshot stores the applied string
        const next = Array.isArray(value) ? value.join(' ') : String(value ?? '');
        return next === oldValue;
    }
    if (key === 'style') {
        if (typeof value === 'string') return value === String(oldValue ?? '');
        if (!value || typeof value !== 'object') return oldValue == null;
        if (!oldValue || typeof oldValue !== 'object') return false;
        // snapshot stores a shallow clone: per-key compare
        for (const sk in value) if (oldValue[sk] !== value[sk]) return false;
        for (const sk in oldValue as Record<string, unknown>) if (!(sk in value)) return false;
        return true;
    }
    if (c === 111) {
        // event handler: snapshot stores the previous reference — skip when identical
        return value === oldValue;
    }
    if (isDangerouslySetInnerHTMLKey(key)) {
        const html = value && typeof value === 'object' && '__html' in value ? String(value.__html) : '';
        const old = oldValue && typeof oldValue === 'object' && '__html' in oldValue ? String(oldValue.__html) : '';
        return html === old;
    }
    if (key === 'value' && isFormControl(element)) {
        return String(value ?? '') === String(oldValue ?? '');
    }
    if (key === 'checked' && element instanceof HTMLInputElement) {
        return Boolean(value) === Boolean(oldValue);
    }
    if (value == null || value === false) {
        // removal path: unchanged only if the previous value was also empty
        return oldValue == null || oldValue === false;
    }
    // generic attribute: snapshot stores the applied string
    return String(value === true ? '' : value) === oldValue;
};

const flattenChildren = (children: Child[]): Child[] => {
    const result: Child[] = [];
    for (const child of children) {
        if (child == null || child === false || child === true) continue;
        if (Array.isArray(child)) {
            const nested = flattenChildren(child);
            for (const n of nested) result.push(n);
        } else {
            result.push(child);
        }
    }
    return result;
};

const resolveTextValue = (child: Child): string => {
    if (isStateValue(child as any)) return String((child as any).value ?? '');
    return String(child);
};

const patchNode = (parent: Node, existing: Node, newChild: Child): void => {
    const childIsState = isStateValue(newChild as any);

    if (typeof newChild !== 'object' || newChild === null || childIsState) {
        const text = resolveTextValue(newChild);
        if (existing.nodeType === Node.TEXT_NODE) {
            if (existing.textContent !== text) {
                existing.textContent = text;
            }
        } else {
            const textNode = document.createTextNode(text);
            parent.replaceChild(textNode, existing);
        }
        return;
    }

    if (isVNodeValue(newChild)) {
        const newTag = (newChild.tagName || '').toLowerCase();
        if (existing.nodeType === Node.ELEMENT_NODE && (existing as Element).tagName.toLowerCase() === newTag) {
            updateElementProps(existing as HTMLElement | SVGElement, newChild.props ?? {});
            reconcileChildren(existing as HTMLElement | SVGElement, newChild.children ?? []);
        } else {
            const fragment = document.createDocumentFragment();
            dom.renderToDOM(newChild, fragment);
            parent.replaceChild(fragment, existing);
        }
        return;
    }

    const text = String(newChild);
    if (existing.nodeType === Node.TEXT_NODE) {
        if (existing.textContent !== text) {
            existing.textContent = text;
        }
    } else {
        const textNode = document.createTextNode(text);
        parent.replaceChild(textNode, existing);
    }
};

export const reconcileChildren = (parent: HTMLElement | SVGElement, children: Child[]): void => {
    const flat = flattenChildren(children);

    const existing: Node[] = [];
    const childNodes = parent.childNodes;
    for (let i = 0; i < childNodes.length; i++) {
        const node = childNodes[i];
        if (node.nodeType === Node.COMMENT_NODE) continue;
        existing.push(node);
    }

    const newLen = flat.length;
    const oldLen = existing.length;
    const minLen = Math.min(newLen, oldLen);

    for (let i = 0; i < minLen; i++) {
        patchNode(parent, existing[i], flat[i]);
    }

    for (let i = oldLen - 1; i >= minLen; i--) {
        parent.removeChild(existing[i]);
    }

    if (newLen > oldLen) {
        const fragment = document.createDocumentFragment();
        for (let i = oldLen; i < newLen; i++) {
            dom.renderToDOM(flat[i], fragment);
        }
        parent.appendChild(fragment);
    }
};