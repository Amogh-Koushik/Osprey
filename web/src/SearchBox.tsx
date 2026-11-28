import { type SubmitEvent, useState } from "react";

interface SearchBoxProps {
  onSearch: (query: string) => void;
}

export function SearchBox({ onSearch }: SearchBoxProps) {
  const [text, setText] = useState("");

  function submit(event: SubmitEvent<HTMLFormElement>) {
    event.preventDefault();
    const query = text.trim();
    if (query !== "") {
      onSearch(query);
    }
  }

  return (
    <form role="search" onSubmit={submit}>
      <input
        type="search"
        aria-label="Search"
        value={text}
        onChange={(event) => {
          setText(event.target.value);
        }}
      />
      <button type="submit">Search</button>
    </form>
  );
}
