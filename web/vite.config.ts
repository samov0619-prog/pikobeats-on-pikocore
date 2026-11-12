import { defineConfig } from 'vite';
import react from '@vitejs/plugin-react';
import { viteSingleFile } from 'vite-plugin-singlefile';

export default defineConfig({
  plugins: [react(), viteSingleFile({ removeViteModuleLoader: true })],
  // Firmware is imported below so Vite can encode it in the final HTML.
  publicDir: false,
  build: {
    emptyOutDir: true,
  },
});
