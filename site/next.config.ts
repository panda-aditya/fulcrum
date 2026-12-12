import type { NextConfig } from "next";

// A static export for GitHub Pages, served from the root of its own domain
// (fulcrum.adityapanda.dev). NEXT_PUBLIC_BASE_PATH serves it under a path instead.
const basePath = process.env.NEXT_PUBLIC_BASE_PATH ?? "";

const nextConfig: NextConfig = {
  output: "export",
  basePath: basePath || undefined,
  trailingSlash: true,
  images: { unoptimized: true },
  env: { NEXT_PUBLIC_BASE_PATH: basePath },
};

export default nextConfig;
