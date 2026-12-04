import { fileURLToPath } from "node:url";
import { defineConfig, type Plugin } from "vite";
import react from "@vitejs/plugin-react";
import tailwindcss from "@tailwindcss/vite";
// @ts-ignore -- plain JS module shared with mock/server.mjs
import { handle } from "./mock/api.mjs";

// `npm run dev`: the mock API answers /api/* and /mock/* inside the dev server.
function mockApi(): Plugin {
  return {
    name: "tiny386-mock-api",
    apply: "serve",
    configureServer(server) {
      server.middlewares.use((req, res, next) => {
        handle(req, res).then((done: boolean) => {
          if (!done) next();
        }, next);
      });
    },
  };
}

export default defineConfig({
  plugins: [react(), tailwindcss(), mockApi()],
  resolve: {
    alias: { "@": fileURLToPath(new URL("./src", import.meta.url)) },
  },
  build: {
    // The firmware serves exactly /, /app.js and /app.css.
    outDir: "dist",
    emptyOutDir: true,
    sourcemap: false,
    cssCodeSplit: false,
    assetsInlineLimit: 1024 * 1024,
    modulePreload: false,
    target: "es2022",
    rollupOptions: {
      output: {
        entryFileNames: "app.js",
        chunkFileNames: "app.js",
        assetFileNames: "app.[ext]",
        codeSplitting: false,
      },
    },
  },
});
