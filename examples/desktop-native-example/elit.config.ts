export default {
    desktop: {
        compiler: 'auto',
        entry: './src/main.ts',
        mode: 'native',
        native: {
            entry: './src/main.ts',
        },
        outDir: './desktop-dist',
    },
};
