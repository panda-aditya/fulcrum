import type { Metadata, Viewport } from "next";
import { Geist_Mono, Instrument_Sans } from "next/font/google";
import "./globals.css";

// The same two faces as adityapanda.dev: Instrument Sans for words, Geist Mono for labels and figures.
const instrumentSans = Instrument_Sans({
  variable: "--font-instrument-sans",
  subsets: ["latin"],
  weight: ["400", "500", "600"],
});

const geistMono = Geist_Mono({
  variable: "--font-geist-mono",
  subsets: ["latin"],
  weight: ["400", "500"],
});

export const metadata: Metadata = {
  title: "Fulcrum · Aditya Panda",
  description:
    "A C++20 limit order book, matching engine and risk engine, running in the browser: drive the live book, break the risk limits, replay Nasdaq-format data to the hash the tests pin.",
};

export const viewport: Viewport = {
  themeColor: "#0b0c0b",
};

export default function RootLayout({
  children,
}: Readonly<{
  children: React.ReactNode;
}>) {
  return (
    <html lang="en" className={`${instrumentSans.variable} ${geistMono.variable} h-full antialiased`}>
      <body className="min-h-full flex flex-col bg-canvas text-ink">{children}</body>
    </html>
  );
}
