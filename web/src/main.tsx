import { StrictMode } from "react";
import { createRoot } from "react-dom/client";

import { SearchBox } from "./SearchBox";

function showQueryInAddressBar(query: string) {
  // Keeping the query in the URL makes a search shareable and lets the back button return to it.
  window.history.pushState(null, "", `?q=${encodeURIComponent(query)}`);
}

const root = document.getElementById("root");
if (root === null) {
  throw new Error("index.html has no #root element");
}
createRoot(root).render(
  <StrictMode>
    <main>
      <h1>Osprey</h1>
      <SearchBox onSearch={showQueryInAddressBar} />
    </main>
  </StrictMode>,
);
