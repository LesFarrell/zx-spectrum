(() => {
    const form = document.getElementById("help-search");
    const input = document.getElementById("help-query");
    const status = document.getElementById("help-search-status");
    const results = document.getElementById("help-search-results");
    const pages = window.zxHelpPages;

    if (!Array.isArray(pages)) {
        status.textContent = "The search index is missing. You can still browse the contents below.";
        return;
    }

    form.hidden = false;
    function search() {
        const query = input.value.trim();
        const terms = query.toLowerCase().split(/\s+/).filter(Boolean);
        results.replaceChildren();
        if (!terms.length) {
            status.textContent = "";
            return;
        }

        const matches = [];
        for (const page of pages) {
            const title = page.title.toLowerCase();
            const body = page.text.toLowerCase();
            const searchable = title + " " + body;
            if (terms.every(term => searchable.includes(term))) {
                const firstTerm = terms.find(term => body.includes(term));
                const position = firstTerm ? body.indexOf(firstTerm) : 0;
                const score = terms.filter(term => title.includes(term)).length * 2
                    + Number(body.includes(terms.join(" ")));
                matches.push({ page, position, score });
            }
        }
        matches.sort((left, right) => right.score - left.score);

        status.textContent = matches.length
            ? matches.length + (matches.length === 1 ? " matching topic." : " matching topics.")
            : "No topics match your search.";
        for (const { page, position } of matches) {
            const item = document.createElement("li");
            const link = document.createElement("a");
            const excerpt = document.createElement("p");
            const start = Math.max(0, position - 42);
            const end = Math.min(page.text.length, position + 125);
            link.href = page.url;
            link.textContent = page.title;
            excerpt.textContent = (start ? "..." : "") + page.text.slice(start, end)
                + (end < page.text.length ? "..." : "");
            item.append(link, excerpt);
            results.append(item);
        }
    }

    form.addEventListener("submit", event => {
        event.preventDefault();
        search();
    });
    input.addEventListener("input", search);
    if (location.hash === "#search") input.focus();
})();
