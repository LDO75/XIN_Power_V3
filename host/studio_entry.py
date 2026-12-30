"""PyInstaller entry point for XIN Power V3 Studio (GUI + standalone --mcp mode)."""

import sys


def main() -> None:
    if "--mcp" in sys.argv:
        from xinpower.mcp_server import main as mcp_main

        mcp_main()
        return

    from xinpower.web_studio import main as studio_main

    studio_main()


if __name__ == "__main__":
    main()
