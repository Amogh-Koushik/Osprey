from osprey.corpus.__main__ import build_parser


def test_parses_the_build_command_with_its_tier() -> None:
    args = build_parser().parse_args(["build", "--tier", "S"])
    assert (args.command, args.tier) == ("build", "S")


def test_parses_the_popularity_command() -> None:
    # Regression: the subcommand was once missing from the parser while its handler existed.
    assert build_parser().parse_args(["popularity"]).command == "popularity"
