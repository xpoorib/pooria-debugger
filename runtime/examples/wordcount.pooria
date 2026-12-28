# Word frequency counter: exercises Strings, Collections and Maps.
use Strings.
use Collections.

fix TEXT be "the quick brown fox jumps over the lazy dog the fox " +
            "the dog barked and the fox ran quick quick quick".

function count_words(text as Text) as Map[Text, Int]
  let counts as Map[Text, Int] be {}.
  for word in Strings.split(text, " ") do
    if Collections.has(counts, word) then
      set counts[word] to counts[word] + 1.
    else
      set counts[word] to 1.
    end
  end
  return counts.
end

let counts be count_words(TEXT).
let words be Collections.sort(Collections.map_keys(counts)).
for w in words do
  let word be to_text(w).
  print(word + ": " + to_text(counts[word])).
end
print("distinct words: " + to_text(len(words))).
