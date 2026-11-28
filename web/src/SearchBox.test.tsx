import { fireEvent, render, screen } from "@testing-library/react";
import userEvent from "@testing-library/user-event";

import { SearchBox } from "./SearchBox";

test("submitting the search box passes the trimmed query to onSearch", async () => {
  const queries: string[] = [];
  render(<SearchBox onSearch={(query) => queries.push(query)} />);

  await userEvent.type(screen.getByRole("searchbox", { name: "Search" }), "  red kite {Enter}");

  expect(queries).toEqual(["red kite"]);
});

test("submitting the search box cancels the browser's page reload", () => {
  render(<SearchBox onSearch={() => undefined} />);

  // dispatchEvent returns false when a handler called preventDefault.
  const notCancelled = fireEvent.submit(screen.getByRole("search"));

  expect(notCancelled).toBe(false);
});

test("submitting a blank search box does not call onSearch", async () => {
  const queries: string[] = [];
  render(<SearchBox onSearch={(query) => queries.push(query)} />);

  await userEvent.type(screen.getByRole("searchbox", { name: "Search" }), "   {Enter}");

  expect(queries).toEqual([]);
});
