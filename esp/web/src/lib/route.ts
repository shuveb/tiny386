import { useSyncExternalStore } from "react";

export type Route =
  | { page: "drives" }
  | { page: "images" }
  | { page: "browse"; image: string | null; path: string };

function safeDecode(s: string): string {
  try {
    return decodeURIComponent(s);
  } catch {
    return s;
  }
}

/** #/drives, #/images, #/browse/<dir>/<name>/<folder>/<folder> */
export function parseHash(hash: string): Route {
  const seg = hash.replace(/^#\/?/, "").split("/").filter(Boolean).map(safeDecode);
  if (seg[0] === "images") return { page: "images" };
  if (seg[0] === "browse") {
    if (seg.length < 3) return { page: "browse", image: null, path: "/" };
    return { page: "browse", image: `${seg[1]}/${seg[2]}`, path: "/" + seg.slice(3).join("/") };
  }
  return { page: "drives" };
}

export function browseHref(image: string | null, path = "/"): string {
  if (!image) return "#/browse";
  const parts = [...image.split("/"), ...path.split("/").filter(Boolean)];
  return "#/browse/" + parts.map(encodeURIComponent).join("/");
}

const subscribe = (l: () => void) => {
  window.addEventListener("hashchange", l);
  return () => window.removeEventListener("hashchange", l);
};

export function useHash(): string {
  return useSyncExternalStore(subscribe, () => window.location.hash);
}

export function navigate(hash: string) {
  window.location.hash = hash;
}
