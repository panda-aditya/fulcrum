import type { NextConfig } from "next";

// A static export for GitHub Pages, served under /fulcrum (the repository's
// path). NEXT_PUBLIC_BASE_PATH overrides it, e.g. "" for a local preview.
const basePath = process.env.NEXT_PUBLIC_BASE_PATH ?? "/fulcrum";

const nextConfig: NextConfig = {
  output: "export",
  basePath: basePath || undefined,
  trailingSlash: true,
  images: { unoptimized: true },
  env: { NEXT_PUBLIC_BASE_PATH: basePath },
};

export default nextConfig;
