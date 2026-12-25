/* Original starter recipes for an offline, zero-configuration installation. */
#include "recipes.h"

#define AMOUNT(item, units, number) { .name = item, .unit = units, .quantity = number, .measured = true }
#define AS_NEEDED(item) { .name = item, .unit = "", .measured = false }

const Recipe recipes_builtin[] = {
    {
        .id = "lemon-garlic-pasta", .title = "Lemon garlic pasta",
        .summary = "A quick pasta with lemon, parsley and a light garlic sauce.",
        .servings = 4, .minutes = 25, .tags = {"pasta", "vegetarian", "dinner"},
        .tag_count = 3,
        .ingredients = {
            AMOUNT("dry pasta", "oz", 12), AMOUNT("olive oil", "tbsp", 3),
            AMOUNT("garlic cloves, minced", "", 4), AMOUNT("lemon juice", "tbsp", 3),
            AMOUNT("chopped parsley", "cup", 0.25), AMOUNT("grated vegetarian hard cheese", "cup", 0.5),
            AS_NEEDED("salt and black pepper")
        }, .ingredient_count = 7,
        .steps = {
            "Cook pasta according to the package. Reserve some cooking water and drain.",
            "Warm oil over low heat and stir in garlic until fragrant without browning.",
            "Add pasta, lemon juice and a splash of pasta water. Toss until glossy.",
            "Fold in parsley and cheese; add additional pasta water and seasoning as needed."
        }, .step_count = 4
    },
    {
        .id = "black-bean-chili", .title = "Black bean and tomato chili",
        .summary = "A pantry-friendly bean chili with peppers and smoky spices.",
        .servings = 4, .minutes = 40, .tags = {"beans", "vegetarian", "vegan", "dinner", "stew"},
        .tag_count = 5,
        .ingredients = {
            AMOUNT("cooked black beans, drained", "cup", 3), AMOUNT("crushed tomatoes", "oz", 15),
            AMOUNT("vegetable broth", "cup", 1), AMOUNT("diced onion", "cup", 1),
            AMOUNT("diced bell pepper", "cup", 1), AMOUNT("olive oil", "tbsp", 1),
            AMOUNT("ground cumin", "tsp", 2), AMOUNT("smoked paprika", "tsp", 1),
            AMOUNT("chili powder", "tsp", 2), AS_NEEDED("salt and lime juice")
        }, .ingredient_count = 10,
        .steps = {
            "Saute onion and bell pepper in the oil until softened.",
            "Stir in the spices briefly, then add tomatoes, broth and beans.",
            "Simmer until the sauce thickens, stirring occasionally; add broth if needed.",
            "Taste and adjust with salt and lime juice."
        }, .step_count = 4
    },
    {
        .id = "chicken-rice-skillet", .title = "Chicken and rice skillet",
        .summary = "A one-pan dinner using fully cooked chicken and rice.",
        .servings = 4, .minutes = 25, .tags = {"chicken", "rice", "dinner", "skillet"},
        .tag_count = 4,
        .ingredients = {
            AMOUNT("fully cooked chicken, diced", "cup", 2), AMOUNT("cooked rice", "cup", 3),
            AMOUNT("frozen peas and carrots", "cup", 1.5), AMOUNT("chicken broth", "cup", 0.5),
            AMOUNT("olive oil", "tbsp", 2), AMOUNT("garlic cloves, minced", "", 2),
            AMOUNT("lemon juice", "tbsp", 1), AS_NEEDED("salt and black pepper")
        }, .ingredient_count = 8,
        .steps = {
            "Warm oil in a skillet, stir in garlic, then add peas and carrots.",
            "Cook until vegetables are tender; add cooked rice and broth.",
            "Stir in the fully cooked chicken and heat the mixture until steaming throughout.",
            "Finish with lemon juice and adjust seasoning."
        }, .step_count = 4
    },
    {
        .id = "buttermilk-pancakes", .title = "Buttermilk pancakes",
        .summary = "Soft breakfast pancakes with a lightly tangy batter.",
        .servings = 4, .minutes = 25, .tags = {"breakfast", "pancakes", "vegetarian"},
        .tag_count = 3,
        .ingredients = {
            AMOUNT("all-purpose flour", "cup", 2), AMOUNT("buttermilk", "cup", 1.75),
            AMOUNT("eggs", "", 2), AMOUNT("unsalted butter, melted", "tbsp", 3),
            AMOUNT("sugar", "tbsp", 2), AMOUNT("baking powder", "tsp", 2),
            AMOUNT("baking soda", "tsp", 0.5), AMOUNT("salt", "tsp", 0.5),
            AS_NEEDED("oil for griddle")
        }, .ingredient_count = 9,
        .steps = {
            "Whisk flour, sugar, baking powder, baking soda and salt.",
            "Whisk buttermilk, eggs and butter separately. Fold wet into dry just until combined.",
            "Portion batter onto a lightly oiled, preheated griddle over medium heat.",
            "Flip when bubbles open and edges set. Cook the second side until golden and centers are set."
        }, .step_count = 4
    },
    {
        .id = "tomato-basil-soup", .title = "Tomato basil soup",
        .summary = "A smooth tomato soup with onion, basil and a splash of cream.",
        .servings = 4, .minutes = 35, .tags = {"soup", "tomato", "vegetarian", "lunch"},
        .tag_count = 4,
        .ingredients = {
            AMOUNT("crushed tomatoes", "oz", 28), AMOUNT("vegetable broth", "cup", 2),
            AMOUNT("diced onion", "cup", 1), AMOUNT("olive oil", "tbsp", 2),
            AMOUNT("garlic cloves, minced", "", 3), AMOUNT("chopped basil", "cup", 0.25),
            AMOUNT("cream", "cup", 0.25), AS_NEEDED("salt and pepper")
        }, .ingredient_count = 8,
        .steps = {
            "Cook onion in oil until soft. Add garlic and stir briefly.",
            "Add tomatoes and broth, then simmer until the flavors blend.",
            "Blend carefully using a suitable immersion blender, then stir in basil and cream.",
            "Warm gently and season to taste."
        }, .step_count = 4
    },
    {
        .id = "chickpea-cucumber-salad", .title = "Chickpea cucumber salad",
        .summary = "A bright salad of chickpeas, cucumber, tomatoes and lemon.",
        .servings = 4, .minutes = 15, .tags = {"salad", "beans", "vegan", "vegetarian", "lunch"},
        .tag_count = 5,
        .ingredients = {
            AMOUNT("cooked chickpeas, drained", "cup", 3), AMOUNT("diced cucumber", "cup", 1.5),
            AMOUNT("cherry tomatoes, halved", "cup", 1), AMOUNT("chopped red onion", "cup", 0.25),
            AMOUNT("olive oil", "tbsp", 3), AMOUNT("lemon juice", "tbsp", 2),
            AMOUNT("chopped parsley", "cup", 0.25), AS_NEEDED("salt and black pepper")
        }, .ingredient_count = 8,
        .steps = {
            "Combine chickpeas, cucumber, tomatoes and onion in a large bowl.",
            "Whisk oil, lemon juice, parsley and seasoning.",
            "Toss with the salad and chill or serve immediately."
        }, .step_count = 3
    },
    {
        .id = "sesame-vegetable-stir-fry", .title = "Sesame vegetable stir-fry",
        .summary = "Crisp mixed vegetables in a savory ginger and sesame sauce.",
        .servings = 3, .minutes = 20, .tags = {"vegetables", "rice", "vegan", "vegetarian", "dinner"},
        .tag_count = 5,
        .ingredients = {
            AMOUNT("broccoli florets", "cup", 2), AMOUNT("sliced carrots", "cup", 1),
            AMOUNT("sliced bell pepper", "cup", 1), AMOUNT("snow peas", "cup", 1),
            AMOUNT("neutral cooking oil", "tbsp", 2), AMOUNT("soy sauce", "tbsp", 3),
            AMOUNT("sesame oil", "tsp", 2), AMOUNT("grated ginger", "tsp", 2),
            AMOUNT("cornstarch", "tsp", 1), AMOUNT("water", "tbsp", 3)
        }, .ingredient_count = 10,
        .steps = {
            "Whisk soy sauce, sesame oil, ginger, cornstarch and water.",
            "Heat cooking oil in a large pan. Stir-fry broccoli and carrots, then add pepper and peas.",
            "When vegetables are tender-crisp, add the sauce and stir until it coats them.",
            "Serve with rice or noodles if desired."
        }, .step_count = 4
    },
    {
        .id = "apple-cinnamon-oats", .title = "Apple cinnamon oatmeal",
        .summary = "Warm oats with diced apple, cinnamon and maple syrup.",
        .servings = 2, .minutes = 15, .tags = {"oats", "apple", "breakfast", "vegetarian"},
        .tag_count = 4,
        .ingredients = {
            AMOUNT("rolled oats", "cup", 1), AMOUNT("milk", "cup", 2),
            AMOUNT("apple, diced", "", 1), AMOUNT("maple syrup", "tbsp", 1),
            AMOUNT("ground cinnamon", "tsp", 0.5), AS_NEEDED("salt")
        }, .ingredient_count = 6,
        .steps = {
            "Bring milk and a little salt to a gentle simmer in a saucepan.",
            "Stir in oats, apple and cinnamon; cook until tender, stirring frequently.",
            "Serve topped with maple syrup."
        }, .step_count = 3
    }
};

const size_t recipes_builtin_count = sizeof(recipes_builtin) / sizeof(recipes_builtin[0]);
