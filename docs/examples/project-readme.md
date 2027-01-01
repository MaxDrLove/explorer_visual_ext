# Explorer Visual Ext

> A **native** Preview pane for the files Windows 11 cannot show.

[![build](https://img.shields.io/badge/build-passing-brightgreen)](https://example.com) ![license](https://img.shields.io/badge/license-MIT-blue)

## Features

- Thumbnails and previews for **330** extensions
- `Markdown`, *HTML*, ~~plain text~~ and spreadsheets
  - nested item one
  - nested item two
    1. deep ordered one
    2. deep ordered two
- [x] Light theme by default
- [ ] Nothing else to do

### Install

```powershell
.\scripts\build.ps1
.\scripts\register.ps1
```

```python
def greet(name: str) -> str:
    """Say hello."""
    return f"Hello, {name}!"   # a comment
```

| Format | Preview | Notes |
| :----- | :-----: | ----: |
| `.md`  | yes     | 1 |
| `.html`| yes     | 22 |
| `.xlsx`| grid    | 333 |

1. First step
2. Second step with a [link](https://example.com "Title")
3. Third step

> Quoted text that spans
> two lines and has `inline code`.

---

#### Small heading

Text with a hard break  
on the second line, an autolink <https://example.org> and an escaped \*star\*.

<div align="center">

**Centered block** written in HTML inside Markdown

</div>
