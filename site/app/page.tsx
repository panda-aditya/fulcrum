import Hero from "@/components/Hero";
import { SiteHeader } from "@/components/Site";
import MarketProvider from "@/components/MarketProvider";
import LiveAside from "@/components/LiveAside";
import BookSection from "@/components/BookSection";
import MatchingSection from "@/components/MatchingSection";
import RiskSection from "@/components/RiskSection";
import ReplaySection from "@/components/ReplaySection";
import SpeedSection from "@/components/SpeedSection";
import { BrokerSection, EvidenceSection, Footer } from "@/components/Static";

export default function Page() {
  return (
    <>
      <SiteHeader />
      <main className="flex-1">
        <Hero />
        <MarketProvider>
          <div className="mx-auto grid max-w-[1440px] gap-x-[clamp(28px,4vw,64px)] gap-y-10 border-t border-border px-[var(--pad)] pb-24 pt-10 lg:grid-cols-[290px_minmax(0,1fr)]">
            <div className="lg:sticky lg:top-24 lg:self-start">
              <LiveAside />
            </div>
            <div className="flex min-w-0 flex-col gap-24">
              <BookSection />
              <MatchingSection />
              <RiskSection />
              <ReplaySection />
              <SpeedSection />
              <BrokerSection />
              <EvidenceSection />
            </div>
          </div>
        </MarketProvider>
      </main>
      <Footer />
    </>
  );
}
