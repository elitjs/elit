/// <reference path="../../packages/test/src/globals.d.ts" />

import { a, div, textarea } from '../../packages/el/src';
import { render, renderToString, snapshotProps, prevPropsMap } from '../../packages/dom/src';
import { createState } from '../../packages/state/src';
import domPackageJson from '../../packages/dom/package.json';

class FakeTextNode {
    constructor(public textContent: string) {}
}

class FakeDocumentFragment {
    children: Array<FakeElement | FakeTextNode> = [];

    appendChild(child: FakeElement | FakeTextNode): FakeElement | FakeTextNode {
        this.children.push(child);
        return child;
    }
}

class FakeElement {
    attributes: Record<string, string> = {};
    children: Array<FakeElement | FakeTextNode | FakeDocumentFragment> = [];
    className = '';
    namespaceURI?: string;
    style: Record<string, string> & { cssText?: string } = {};
    value = '';

    private html = '';

    constructor(public tagName: string) {}

    get innerHTML(): string {
        return this.html;
    }

    set innerHTML(value: string) {
        this.html = value;
        this.children = [];
    }

    appendChild(child: FakeElement | FakeTextNode | FakeDocumentFragment): FakeElement | FakeTextNode | FakeDocumentFragment {
        this.children.push(child);
        return child;
    }

    setAttribute(name: string, value: string): void {
        this.attributes[name] = value;
    }

    getAttribute(name: string): string | null {
        return Object.prototype.hasOwnProperty.call(this.attributes, name)
            ? this.attributes[name]
            : null;
    }
}

function createFakeDocument() {
    return {
        createDocumentFragment: () => new FakeDocumentFragment(),
        createElement: (tagName: string) => new FakeElement(tagName),
        createElementNS: (namespaceURI: string, tagName: string) => {
            const element = new FakeElement(tagName);
            element.namespaceURI = namespaceURI;
            return element;
        },
        createTextNode: (text: string) => new FakeTextNode(text),
        getElementById: () => null,
    };
}

describe('dom renderer props', () => {
    beforeEach(() => {
        (globalThis as any).document = createFakeDocument();
    });

    afterEach(() => {
        delete (globalThis as any).document;
    });

    it('does not treat rel as a ref object', async () => {
        const root = new FakeElement('root');

        render(root as any, div(
            a({ href: 'https://example.com', target: '_blank', rel: 'noreferrer' }, 'Open'),
        ));

        await new Promise((resolve) => setTimeout(resolve, 0));

        const wrapper = root.children[0] as FakeElement;
        const link = wrapper.children[0] as FakeElement;
        expect(link.getAttribute('rel')).toBe('noreferrer');
        expect(link.getAttribute('target')).toBe('_blank');
    });

    it('still assigns ref objects to the rendered element', async () => {
        const root = new FakeElement('root');
        const ref: { current: HTMLElement | null } = { current: null };

        render(root as any, div(
            a({ href: '#', ref }, 'Open'),
        ));

        await new Promise((resolve) => setTimeout(resolve, 0));

        expect(ref.current).toBeDefined();
        expect(ref.current?.tagName).toBe('a');
    });

    it('sets textarea value through the DOM property', () => {
        const root = new FakeElement('root');

        render(root as any, div(
            textarea({ value: 'Preset message' }),
        ));

        const wrapper = root.children[0] as FakeElement;
        const field = wrapper.children[0] as FakeElement;
        expect(field.value).toBe('Preset message');
        expect(field.getAttribute('value')).toBeNull();
        expect(field.children).toHaveLength(0);
    });

    it('renders State children as live text nodes', () => {
        const root = new FakeElement('root');
        const label = createState('initial');

        render(root as any, div(label));

        const wrapper = root.children[0] as FakeElement;
        const textNode = wrapper.children[0] as FakeTextNode;
        expect(textNode.textContent).toBe('initial');

        label.value = 'updated';
        expect(textNode.textContent).toBe('updated');
    });

    it('renders textarea values as text content in SSR output', () => {
        expect(renderToString(textarea({ value: 'Preset message' }))).toBe('<textarea>Preset message</textarea>');
    });
});

describe('dom renderer elit-version', () => {
    beforeEach(() => {
        (globalThis as any).document = createFakeDocument();
    });

    afterEach(() => {
        delete (globalThis as any).document;
    });

    it('stamps the elit-version attribute on the mounted root element', () => {
        const root = new FakeElement('root');

        render(root as any, div('Hello'));

        expect(root.getAttribute('elit-version')).toBe(domPackageJson.version);
    });
});

// Characterization tests for snapshotProps: storage rules per key kind —
// `style`/`dangerouslySetInnerHTML` are shallow-cloned (callers mutate these in
// place), `class`/`className` and generic attributes store the coerced string
// that was applied (so the diff can compare with `===`), and event handlers /
// booleans / other values keep the raw reference. These tests pin that contract
// so future changes have to update the expectations deliberately.
describe('snapshotProps contract', () => {
    it('shallow-clones style objects so later caller mutations do not leak in', () => {
        const shared: { color: string; fontSize?: string } = { color: 'red', fontSize: '12px' };
        const snap = snapshotProps({ style: shared });

        delete shared.fontSize;

        // Style is still shallow-cloned at the top level: removing a key from the
        // caller's object after snapshotting must NOT affect the snapshot.
        expect((snap['style'] as { fontSize?: string }).fontSize).toBe('12px');
    });

    it('stores class/className as the coerced string that was applied', () => {
        const classes = ['btn', 'active'];
        const snap = snapshotProps({ class: classes });

        classes.push('extra');

        // The snapshot captured the joined string at snapshot time; mutating the
        // caller's array afterwards cannot leak into it.
        expect(snap['class']).toBe('btn active');
    });

    it('stores generic attributes as coerced strings (no live object reference)', () => {
        const shared = { color: 'red' };
        const snap = snapshotProps({ 'data-style': shared });

        shared.color = 'blue';

        // Generic attributes mirror what setAttribute would apply, so the snapshot
        // holds the coerced string — later caller mutations cannot leak into it.
        expect(snap['data-style']).toBe(String(shared));
    });

    it('coerces non-string attribute values (e.g. Date) to their attribute string form', () => {
        const date = new Date(0);
        const snap = snapshotProps({ 'data-ts': date });

        // Generic attributes mirror setAttribute semantics: the snapshot stores the
        // string form of the value and keeps no live reference.
        expect(snap['data-ts']).toBe(date.toString());
    });

    it('stores event handlers by reference (identity is the diff signal)', () => {
        const onClick = () => {};
        const snap = snapshotProps({ onClick });

        expect(snap['onClick']).toBe(onClick);
    });

    it('skips State values (live values are resolved at diff time, not snapshotted)', () => {
        const state = createState('initial');
        const snap = snapshotProps({ 'data-state': state });

        expect('data-state' in snap).toBe(false);
    });

    it('skips the ref key', () => {
        const ref = { current: null };
        const snap = snapshotProps({ ref });

        expect('ref' in snap).toBe(false);
    });
});

describe('prevPropsMap lifecycle', () => {
    beforeEach(() => {
        (globalThis as any).document = createFakeDocument();
    });

    afterEach(() => {
        delete (globalThis as any).document;
    });

    it('stores a snapshot after initial render so the first reactive update can diff', () => {
        const root = new FakeElement('root');

        render(root as any, div({ id: 'host' }, div({ id: 'child', style: { color: 'red' } })));

        const child = (root.children[0] as FakeElement).children[0] as FakeElement;
        const snap = prevPropsMap.get(child as any);

        // Without this initial snapshot, the first reactive update would have nothing to
        // diff against and would skip removal of stale keys.
        expect(snap).toBeDefined();
        expect((snap as { style: { color: string } }).style.color).toBe('red');
    });
});