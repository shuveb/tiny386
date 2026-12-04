import { useSyncExternalStore } from "react";

export type Route =
  | { page: "drives" }
  /** folder: "floppy", "hdd/DOS", "builtin"; null: where the page chooses to start */
  | { page: "images"; folder: string | null }
  | { page: "browse"; image: string | null; path: string }
  | { page: "settings" };

function safeDecode(s: string): string {
  try {
    return decodeURIComponent(s);
  } catch {
    return s;
  }
}

/** #/drives, #/images/<folder id>, #/browse/<image id>/<folder>/<folder>, #/settings.
 *  An image id is "<dir>/<folders>/<name>.IMG": it ends at the first part with .IMG
 *  (folders on the card have no dot in their names). */
export function parseHash(hash: string): Route {
  const seg = hash.replace(/^#\/?/, "").split("/").filter(Boolean).map(safeDecode);
  if (seg[0] === "images") return { page: "images", folder: seg.length > 1 ? seg.slice(1).join("/") : null };
  if (seg[0] === "settings") return { page: "settings" };
  if (seg[0] === "browse") {
    const end = seg.findIndex((s, i) => i >= 2 && /\.img$/i.test(s));
    if (end < 0) return { page: "browse", image: null, path: "/" };
    return { page: "browse", image: seg.slice(1, end + 1).join("/"), path: "/" + seg.slice(end + 1).join("/") };
  }
  return { page: "drives" };
}

export function browseHref(image: string | null, path = "/"): string {
  if (!image) return "#/browse";
  const parts = [...image.split("/"), ...path.split("/").filter(Boolean)];
  return "#/browse/" + parts.map(encodeURIComponent).join("/");
}

export function imagesHref(folder: string): string {
  return "#/images/" + folder.split("/").map(encodeURIComponent).join("/");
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
