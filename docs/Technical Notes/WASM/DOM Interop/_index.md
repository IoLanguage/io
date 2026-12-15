# DOM Interop

Io code running in a page reaches the DOM through the Io↔JavaScript bridge. There are no DOM-specific bindings: the `JS` object stands for JavaScript's `globalThis`, and every element, event and Web API is an ordinary JS object that Io sends messages to. (An earlier build had its own `DOM` and `Element` objects. The bridge replaced them.)

## Quick Start

```io
// The page body
body := JS document body
body tagName println                    // BODY

// Create and attach an element
div := JS document createElement("div")
div set("textContent", "Hello from Io!")
div style setProperty("color", "blue")
div classList add("greeting")
body appendChild(div)

// Find an element and change it
el := JS document getElementById("myId")
el setAttribute("data-count", "42")
el getAttribute("data-count") println   // 42
```

## How a message becomes a JS operation

A JS object in Io is a `JSObject`. A message it doesn't understand itself is forwarded to JavaScript:

| Io | JavaScript | Notes |
|----|------------|-------|
| `el tagName` | `el.tagName` | No arguments: read the property |
| `el click` | `el.click()` | No arguments and the property is a function: call it |
| `el setAttribute("id", "demo")` | `el.setAttribute("id", "demo")` | With arguments: call the method |
| `el set("textContent", "hi")` | `el.textContent = "hi"` | Set a property; returns the object |
| `el get("onclick")` | `el.onclick` | Read a property and never call it |
| `nodes at(0)` | `nodes[0]` | Index |
| `fn call(1, 2)` | `fn(1, 2)` | Call a function object |

Two cases need `get`:

- **A property that holds a function you want, not its result.** `JS Array` calls `Array()` and answers an empty list. `JS get("Array")` answers the function, so `JS get("Array") from(nodes)` calls `Array.from`.
- **A name Io already answers.** A `JSObject` is an Io object, so `type`, `clone`, `print` and the other slots every Io object has are not forwarded. `event type` answers `"JSObject"`; `event get("type")` answers `"click"`.

## Values

- Numbers, strings, booleans, `nil`/`null`, Lists and arrays, and Maps are copied across. Everything else, including every DOM node, crosses by reference: Io holds a `JSObject` for it, and the same node always compares equal.
- A lookup that finds nothing answers `nil`: `JS document querySelector("h7") isNil` is `true`.
- An error thrown by JS is an Io exception, which `try` catches. Its error text starts with `JS error: `.

A `NodeList` or `HTMLCollection` is a JS object, not an array, so it arrives by reference. Read it with `length` and `at`, or copy it into an Io List:

```io
items := JS document querySelectorAll("li")
items length println
items at(0) textContent println

JS get("Array") from(items) foreach(el, el textContent println)
```

Building a tree:

```io
ul := JS document createElement("ul")
3 repeat(i,
    li := JS document createElement("li")
    li set("textContent", "Item " .. (i + 1))
    ul appendChild(li)
)
JS document body appendChild(ul)
ul children length println   // 3
```

## Events and callbacks

An Io block passed to JavaScript arrives there as a function. Calling it runs the block:

```io
button := JS document createElement("button")
button set("textContent", "Click me")
button addEventListener("click", block(event,
    writeln("clicked: ", event get("type"), " on ", event target tagName)
))
JS document body appendChild(button)

JS setTimeout(block("fired!" println), 100)
```

The handler runs inside the browser's event dispatch, as a JS handler would, so `event preventDefault` works when it is sent during the handler. What a handler may do when it needs to wait is described in [`browser/README.md`](https://github.com/IoLanguage/io/blob/master/browser/README.md).

## Promises: fetch and other async APIs

A JS Promise arrives in Io as a future. `await` waits for it without blocking the page, and other coroutines run meanwhile:

```io
response := JS fetch("data.json") await
response status println
text := response text await
```

A rejected Promise raises an Io exception at the `await`.

## Architecture

### Handles

Neither side holds a pointer into the other. JS keeps a table from integers to JS values; an Io `JSObject` holds one of those integers. Io keeps a table from integers to Io objects; a JS proxy for an Io object (a block passed as a callback, for example) holds one of those.

```
Io code              C (WASM)                    JS
─────────           ──────────                  ──────
JS document body →  js_call(global, "document") → handle 7
                    js_call(7, "body")          → handle 8
el tagName       →  js_call(8, "tagName")       → "BODY" (copied)
```

### Garbage collection

When Io's collector frees a `JSObject`, its handle is released and JS can collect the value. When JS collects a proxy for an Io object, a `FinalizationRegistry` releases the Io handle. Io objects that JS still refers to are roots for Io's collector.

### Buffer

Values cross in a buffer inside the WebAssembly memory that grows to fit, so strings and lists have no size limit.

The wire format, the handle tables and the full list of imports and exports are in [`agents/wasm/Bridge.md`](https://github.com/IoLanguage/io/blob/master/agents/wasm/Bridge.md).

## Limits

- **JS iterators are not walked for you.** They arrive by reference. Convert on the JS side (`JS get("Array") from(x)`) to get an Io List.
- **A call from Io to JS takes at most 32 arguments.**
- **Every access crosses the bridge.** A loop that touches the DOM thousands of times pays for each crossing; where that matters, do the loop in a JS function made with `jsfunction("...")` and call it once.
